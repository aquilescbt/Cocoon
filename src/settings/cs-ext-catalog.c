/* cs-ext-catalog.c: Cocoon Settings, extension catalog, installed records,
 * compatibility and conflict rules, and the execution plan of a
 * transaction (ported from Waydroid Helper's extensions/models.py,
 * settings.py, resolver.py and hooks.py)
 *
 * Copyright 2027 aquilescbt
 * Ported to C from Waydroid Helper (https://github.com/ayasa520/waydroid-helper),
 * Copyright 2024 rikka (ayasa520) and contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "cs-ext-internal.h"

#include <glib/gstdio.h>
#include <unistd.h>

#include <string.h>

const char *const cs_hook_phases[] = {
  "pre_install", "post_install", "pre_upgrade", "post_upgrade", "pre_remove", "post_remove", NULL
};

const char *
cs_op_kind_name (CsOpKind kind)
{
  static const char *names[] = { "install", "upgrade", "downgrade", "reinstall", "switch_variant", "uninstall" };
  return names[kind];
}

/* ---- Small helpers ------------------------------------------------------------ */

/* str() of a JSON value, as Python would print it */
static char *
value_str (JsonNode *node)
{
  GType type;

  if (!node || JSON_NODE_HOLDS_NULL (node))
    return g_strdup ("None");
  if (!JSON_NODE_HOLDS_VALUE (node))
    return cs_json_to_string (node, FALSE);
  type = json_node_get_value_type (node);
  if (type == G_TYPE_STRING)
    return g_strdup (json_node_get_string (node));
  if (type == G_TYPE_INT64)
    return g_strdup_printf ("%" G_GINT64_FORMAT, json_node_get_int (node));
  if (type == G_TYPE_BOOLEAN)
    return g_strdup (json_node_get_boolean (node) ? "True" : "False");
  if (type == G_TYPE_DOUBLE)
    {
      char buf[G_ASCII_DTOSTR_BUF_SIZE];
      g_ascii_dtostr (buf, sizeof buf, json_node_get_double (node));
      if (!strpbrk (buf, ".eEn"))
        return g_strconcat (buf, ".0", NULL);
      return g_strdup (buf);
    }
  return g_strdup ("");
}

static gboolean
truthy (JsonNode *node)
{
  GType type;

  if (!node || JSON_NODE_HOLDS_NULL (node))
    return FALSE;
  if (JSON_NODE_HOLDS_ARRAY (node))
    return json_array_get_length (json_node_get_array (node)) > 0;
  if (JSON_NODE_HOLDS_OBJECT (node))
    return json_object_get_size (json_node_get_object (node)) > 0;
  type = json_node_get_value_type (node);
  if (type == G_TYPE_STRING)
    return *json_node_get_string (node) != '\0';
  if (type == G_TYPE_INT64)
    return json_node_get_int (node) != 0;
  if (type == G_TYPE_DOUBLE)
    return json_node_get_double (node) != 0;
  if (type == G_TYPE_BOOLEAN)
    return json_node_get_boolean (node);
  return FALSE;
}

/* str(data[key]) when present, with a fallback member, else error */
static char *
required_str (JsonObject *data, const char *key, GError **error)
{
  JsonNode *node = json_object_get_member (data, key);

  if (!node)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "'%s'", key);
      return NULL;
    }
  return value_str (node);
}

/* str(data.get(key) or fallback) */
static char *
optional_str (JsonObject *data, const char *key, const char *fallback)
{
  JsonNode *node = json_object_get_member (data, key);
  return truthy (node) ? value_str (node) : g_strdup (fallback);
}

static JsonArray *
str_array (JsonObject *data, const char *key)
{
  JsonNode *node = json_object_get_member (data, key);
  JsonArray *out = json_array_new ();

  if (truthy (node) && JSON_NODE_HOLDS_ARRAY (node))
    {
      JsonArray *in = json_node_get_array (node);
      for (guint i = 0; i < json_array_get_length (in); i++)
        {
          g_autofree char *s = value_str (json_array_get_element (in, i));
          json_array_add_string_element (out, s);
        }
    }
  return out;
}

static JsonObject *
str_map (JsonObject *data, const char *key)
{
  JsonNode *node = json_object_get_member (data, key);
  JsonObject *out = json_object_new ();

  if (truthy (node) && JSON_NODE_HOLDS_OBJECT (node))
    {
      JsonObjectIter iter;
      const char *k;
      JsonNode *v;
      json_object_iter_init (&iter, json_node_get_object (node));
      while (json_object_iter_next (&iter, &k, &v))
        {
          g_autofree char *s = value_str (v);
          json_object_set_string_member (out, k, s);
        }
    }
  return out;
}

static gint64
int_value (JsonObject *data, const char *key, gint64 fallback)
{
  JsonNode *node = json_object_get_member (data, key);
  GType type;

  if (!truthy (node) || !JSON_NODE_HOLDS_VALUE (node))
    return fallback;
  type = json_node_get_value_type (node);
  if (type == G_TYPE_INT64)
    return json_node_get_int (node);
  if (type == G_TYPE_DOUBLE)
    return (gint64) json_node_get_double (node);
  if (type == G_TYPE_BOOLEAN)
    return json_node_get_boolean (node);
  if (type == G_TYPE_STRING)
    return g_ascii_strtoll (json_node_get_string (node), NULL, 10);
  return fallback;
}

static JsonNode *
object_node (JsonObject *object)
{
  return json_node_init_object (json_node_alloc (), object);
}

static gboolean
array_has (JsonArray *array, const char *s)
{
  for (guint i = 0; array && i < json_array_get_length (array); i++)
    if (g_strcmp0 (json_array_get_string_element (array, i), s) == 0)
      return TRUE;
  return FALSE;
}

char *
cs_object_fingerprint (JsonObject *object)
{
  g_autoptr(JsonNode) node = NULL;

  if (!object)
    return g_strdup ("null");
  node = json_node_init_object (json_node_alloc (), object);
  return cs_json_to_string (node, FALSE);
}

/* ---- min_helper and release settings ---------------------------------------------- */

static char *
minimum_version (JsonObject *data)
{
  JsonNode *node = json_object_get_member (data, "min_helper");

  if (!node)
    return g_strdup ("");
  if (JSON_NODE_HOLDS_VALUE (node) && json_node_get_value_type (node) == G_TYPE_STRING &&
      *json_node_get_string (node))
    return g_strdup (json_node_get_string (node));
  return g_strdup ("?");
}

char *
cs_helper_requirement (const char *minimum)
{
  if (!minimum || !*minimum)
    return g_strdup ("");
  if (!g_regex_match_simple ("^[0-9]+\\.[0-9]+\\.[0-9]+$", minimum, 0, 0))
    return g_strdup (S_("This release declares an invalid minimum Helper version."));
  if (!cs_version_meets (CS_HELPER_VERSION, minimum))
    return cs_fmt (S_("Requires Waydroid Helper {0} or later (Cocoon Settings is based on it). You have {1}. Update Cocoon to continue."),
                   "0", minimum, "1", CS_HELPER_VERSION, NULL);
  return g_strdup ("");
}

static gboolean
printable_text (JsonNode *node)
{
  const char *s;
  g_autofree char *trimmed = NULL;

  if (!node || !JSON_NODE_HOLDS_VALUE (node) || json_node_get_value_type (node) != G_TYPE_STRING)
    return FALSE;
  s = json_node_get_string (node);
  trimmed = g_strstrip (g_strdup (s));
  if (!*trimmed)
    return FALSE;
  for (const char *p = s; *p; p = g_utf8_next_char (p))
    {
      gunichar c = g_utf8_get_char (p);
      if (!g_unichar_isprint (c) && c != ' ')
        return FALSE;
    }
  return TRUE;
}

/* Enum settings of a release; empty when anything is off (like the Python
 * version, which drops them all rather than the release) */
static JsonArray *
parse_settings (JsonObject *data, const char *minimum, JsonObject *props)
{
  JsonArray *result = json_array_new ();
  g_autofree char *requirement = cs_helper_requirement (minimum);
  JsonArray *raw = cs_json_array (data, "settings");
  g_autoptr(GHashTable) ids = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GHashTable) keys = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

  if (!minimum || !*minimum || *requirement || !raw)
    return result;
  for (guint i = 0; i < json_array_get_length (raw); i++)
    {
      JsonNode *field_node = json_array_get_element (raw, i);
      JsonObject *field, *item;
      JsonNode *name, *key, *subtitle;
      JsonArray *choices, *out_choices;
      const char *key_s;
      g_autofree char *lower = NULL;

      if (!JSON_NODE_HOLDS_OBJECT (field_node))
        goto invalid;
      field = json_node_get_object (field_node);
      if (g_strcmp0 (cs_json_str (field, "type", NULL), "enum") != 0)
        goto invalid;
      name = json_object_get_member (field, "id");
      key = json_object_get_member (field, "property");
      if (!printable_text (name) || !g_regex_match_simple ("^[A-Za-z0-9_-]+$", json_node_get_string (name), 0, 0) ||
          g_hash_table_contains (ids, json_node_get_string (name)))
        goto invalid;
      if (!printable_text (key))
        goto invalid;
      key_s = json_node_get_string (key);
      lower = g_ascii_strdown (key_s, -1);
      if (!g_regex_match_simple ("^[A-Za-z0-9_.-]+$", key_s, 0, 0) || !json_object_has_member (props, key_s) ||
          g_hash_table_contains (keys, lower))
        goto invalid;
      choices = cs_json_array (field, "choices");
      if (!choices)
        goto invalid;
      out_choices = json_array_new ();
      for (guint j = 0; j < json_array_get_length (choices); j++)
        {
          JsonNode *choice = json_array_get_element (choices, j);
          JsonNode *value = JSON_NODE_HOLDS_OBJECT (choice)
                            ? json_object_get_member (json_node_get_object (choice), "value") : choice;
          const char *v;
          g_autofree char *stripped = NULL;
          if (!printable_text (value))
            {
              json_array_unref (out_choices);
              goto invalid;
            }
          v = json_node_get_string (value);
          stripped = g_strstrip (g_strdup (v));
          if (!g_str_equal (stripped, v) || strchr (v, '%') || array_has (out_choices, v))
            {
              json_array_unref (out_choices);
              goto invalid;
            }
          json_array_add_string_element (out_choices, v);
        }
      if (!array_has (out_choices, cs_json_str (props, key_s, "")))
        {
          json_array_unref (out_choices);
          goto invalid;
        }
      g_hash_table_add (ids, g_strdup (json_node_get_string (name)));
      g_hash_table_add (keys, g_steal_pointer (&lower));
      item = json_object_new ();
      json_object_set_string_member (item, "id", json_node_get_string (name));
      json_object_set_string_member (item, "type", "enum");
      json_object_set_string_member (item, "property", key_s);
      json_object_set_array_member (item, "choices", out_choices);
      subtitle = json_object_get_member (field, "subtitle");
      if (printable_text (subtitle))
        json_object_set_string_member (item, "subtitle", json_node_get_string (subtitle));
      json_array_add_object_element (result, item);
    }
  return result;

invalid:
  json_array_unref (result);
  return json_array_new ();
}

/* ---- Hooks ----------------------------------------------------------------------- */

JsonObject *
cs_hooks_normalize (JsonNode *raw_node, GError **error)
{
  JsonObject *raw, *out, *units, *su;
  JsonNode *seccomp, *su_node;
  JsonArray *names;
  g_autoptr(GHashTable) seen = g_hash_table_new (g_str_hash, g_str_equal);

  if (raw_node && !JSON_NODE_HOLDS_NULL (raw_node) && !JSON_NODE_HOLDS_OBJECT (raw_node))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "hooks must be a mapping");
      return NULL;
    }
  raw = raw_node && JSON_NODE_HOLDS_OBJECT (raw_node) ? json_node_get_object (raw_node) : NULL;
  out = json_object_new ();
  json_object_set_object_member (out, "props", raw ? str_map (raw, "props") : json_object_new ());
  for (int i = 0; cs_hook_phases[i]; i++)
    {
      JsonNode *phase = raw ? json_object_get_member (raw, cs_hook_phases[i]) : NULL;
      if (truthy (phase) && JSON_NODE_HOLDS_ARRAY (phase))
        json_object_set_member (out, cs_hook_phases[i], json_node_copy (phase));
      else
        json_object_set_array_member (out, cs_hook_phases[i], json_array_new ());
    }
  json_object_set_object_member (out, "notices", raw ? str_map (raw, "notices") : json_object_new ());

  seccomp = raw ? json_object_get_member (raw, "seccomp_allow") : NULL;
  names = json_array_new ();
  if (seccomp)
    {
      if (!JSON_NODE_HOLDS_ARRAY (seccomp))
        goto bad_seccomp;
      for (guint i = 0; i < json_array_get_length (json_node_get_array (seccomp)); i++)
        {
          JsonNode *n = json_array_get_element (json_node_get_array (seccomp), i);
          if (!JSON_NODE_HOLDS_VALUE (n) || json_node_get_value_type (n) != G_TYPE_STRING)
            goto bad_seccomp;
          json_array_add_string_element (names, json_node_get_string (n));
        }
    }
  json_object_set_array_member (out, "seccomp_allow", names);

  su_node = raw ? json_object_get_member (raw, "systemd_user") : NULL;
  units = json_object_new ();
  json_object_set_array_member (units, "link", json_array_new ());
  json_object_set_array_member (units, "enable", json_array_new ());
  json_object_set_object_member (out, "systemd_user", units);
  if (su_node)
    {
      if (!JSON_NODE_HOLDS_OBJECT (su_node))
        goto bad_units;
      su = json_node_get_object (su_node);
      {
        g_autoptr(GList) members = json_object_get_members (su);
        for (GList *l = members; l; l = l->next)
          if (!g_str_equal (l->data, "link") && !g_str_equal (l->data, "enable"))
            goto bad_units;
      }
      for (const char *const *action = (const char *const[]) { "link", "enable", NULL }; *action; action++)
        {
          JsonNode *list = json_object_get_member (su, *action);
          JsonArray *dest = json_object_get_array_member (units, *action);
          if (!list)
            continue;
          if (!JSON_NODE_HOLDS_ARRAY (list))
            {
              g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "systemd_user.%s expects paths to service or socket units under host/", *action);
              json_object_unref (out);
              return NULL;
            }
          for (guint i = 0; i < json_array_get_length (json_node_get_array (list)); i++)
            {
              JsonNode *n = json_array_get_element (json_node_get_array (list), i);
              const char *path;
              if (!JSON_NODE_HOLDS_VALUE (n) || json_node_get_value_type (n) != G_TYPE_STRING ||
                  !g_regex_match_simple ("^host/[A-Za-z0-9_.-]+\\.(service|socket)$",
                                         (path = json_node_get_string (n)), 0, 0))
                {
                  g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                               "systemd_user.%s expects paths to service or socket units under host/", *action);
                  json_object_unref (out);
                  return NULL;
                }
              if (g_hash_table_contains (seen, path))
                {
                  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                       "systemd_user unit paths must be unique");
                  json_object_unref (out);
                  return NULL;
                }
              g_hash_table_add (seen, (gpointer) path);
              json_array_add_string_element (dest, path);
            }
        }
    }
  return out;

bad_seccomp:
  json_array_unref (names);
  json_object_unref (out);
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "seccomp_allow expects a list of syscall names");
  return NULL;
bad_units:
  json_object_unref (out);
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "systemd_user expects link and enable lists");
  return NULL;
}

JsonObject *
cs_rel_hooks (JsonObject *release)
{
  return cs_json_object (release, "hooks");
}

GPtrArray *
cs_hooks_active_phases (JsonObject *hooks)
{
  GPtrArray *phases = g_ptr_array_new ();

  for (int i = 0; cs_hook_phases[i]; i++)
    {
      JsonArray *steps = cs_json_array (hooks, cs_hook_phases[i]);
      if (steps && json_array_get_length (steps))
        g_ptr_array_add (phases, (gpointer) cs_hook_phases[i]);
    }
  return phases;
}

GStrv
cs_hooks_unit_paths (JsonObject *hooks)
{
  JsonObject *su = cs_json_object (hooks, "systemd_user");
  g_auto(GStrv) link = cs_json_strv (su, "link");
  g_auto(GStrv) enable = cs_json_strv (su, "enable");
  g_autoptr(GStrvBuilder) b = g_strv_builder_new ();

  g_strv_builder_addv (b, (const char **) link);
  g_strv_builder_addv (b, (const char **) enable);
  return g_strv_builder_end (b);
}

/* ---- Catalog ------------------------------------------------------------------------ */

static JsonObject *
normalize_release (JsonObject *data, GError **error)
{
  JsonObject *r = json_object_new ();
  g_autofree char *id = required_str (data, "id", error);
  g_autofree char *version = NULL, *path = NULL, *minimum = NULL;
  JsonObject *sources = json_object_new (), *hooks;
  JsonNode *sources_node;

  if (!id || !(version = required_str (data, "version", error)) || !(path = required_str (data, "path", error)))
    goto fail;
  json_object_set_string_member (r, "id", id);
  {
    g_autofree char *package = optional_str (data, "package_name", id);
    json_object_set_string_member (r, "package_name", package);
  }
  json_object_set_string_member (r, "version", version);
  if (truthy (json_object_get_member (data, "variant")))
    {
      g_autofree char *v = value_str (json_object_get_member (data, "variant"));
      json_object_set_string_member (r, "variant", v);
    }
  else
    json_object_set_null_member (r, "variant");
  json_object_set_string_member (r, "path", path);
  {
    g_autofree char *d = optional_str (data, "description", "");
    json_object_set_string_member (r, "description", d);
  }
  json_object_set_array_member (r, "android_versions", str_array (data, "android_versions"));
  json_object_set_array_member (r, "arch", str_array (data, "arch"));
  json_object_set_int_member (r, "created_at", int_value (data, "created_at", 0));
  json_object_set_array_member (r, "files", str_array (data, "files"));
  sources_node = json_object_get_member (data, "sources");
  if (truthy (sources_node) && JSON_NODE_HOLDS_OBJECT (sources_node))
    {
      JsonObjectIter iter;
      const char *arch;
      JsonNode *items;
      json_object_iter_init (&iter, json_node_get_object (sources_node));
      while (json_object_iter_next (&iter, &arch, &items))
        {
          JsonArray *list = json_array_new ();
          for (guint i = 0; JSON_NODE_HOLDS_ARRAY (items) && i < json_array_get_length (json_node_get_array (items)); i++)
            {
              JsonNode *item_node = json_array_get_element (json_node_get_array (items), i);
              JsonObject *item, *src;
              g_autofree char *filename = NULL, *url = NULL;
              if (!JSON_NODE_HOLDS_OBJECT (item_node))
                continue;
              item = json_node_get_object (item_node);
              if (!(filename = required_str (item, "filename", error)) || !(url = required_str (item, "url", error)))
                {
                  json_array_unref (list);
                  json_object_unref (sources);
                  goto fail;
                }
              src = json_object_new ();
              json_object_set_string_member (src, "filename", filename);
              json_object_set_string_member (src, "url", url);
              for (const char *const *k = (const char *const[]) { "sha256", "md5", NULL }; *k; k++)
                {
                  if (truthy (json_object_get_member (item, *k)))
                    {
                      g_autofree char *v = value_str (json_object_get_member (item, *k));
                      json_object_set_string_member (src, *k, v);
                    }
                  else
                    json_object_set_null_member (src, *k);
                }
              json_array_add_object_element (list, src);
            }
          json_object_set_array_member (sources, arch, list);
        }
    }
  json_object_set_object_member (r, "sources", sources);
  minimum = minimum_version (data);
  hooks = cs_hooks_normalize (json_object_get_member (data, "hooks"), error);
  if (!hooks)
    goto fail;
  json_object_set_object_member (r, "hooks", hooks);
  json_object_set_string_member (r, "min_helper", minimum);
  json_object_set_array_member (r, "settings", parse_settings (data, minimum, cs_json_object (hooks, "props")));
  {
    g_autofree char *notes = optional_str (data, "release_notes", "");
    json_object_set_string_member (r, "release_notes", notes);
  }
  return r;

fail:
  json_object_unref (r);
  return NULL;
}

static JsonObject *
normalize_extension (JsonObject *data, GError **error)
{
  JsonObject *e = json_object_new ();
  g_autofree char *id = required_str (data, "id", error);
  g_autofree char *name = NULL, *category = NULL, *summary = NULL, *description = NULL;
  JsonArray *variants = json_array_new (), *releases = json_array_new ();
  JsonArray *raw;

  json_object_set_array_member (e, "variants", variants);
  json_object_set_array_member (e, "releases", releases);
  if (!id || !(name = required_str (data, "name", error)) || !(category = required_str (data, "category", error)))
    goto fail;
  summary = optional_str (data, "summary", "");
  description = optional_str (data, "description", summary);
  json_object_set_string_member (e, "id", id);
  json_object_set_string_member (e, "name", name);
  json_object_set_string_member (e, "category", category);
  json_object_set_string_member (e, "summary", summary);
  json_object_set_string_member (e, "description", description);
  {
    g_autofree char *homepage = optional_str (data, "homepage", "");
    g_autofree char *gpu = optional_str (data, "gpu_driver", "");
    json_object_set_string_member (e, "homepage", homepage);
    json_object_set_string_member (e, "gpu_driver", gpu);
  }
  json_object_set_array_member (e, "tags", str_array (data, "tags"));
  json_object_set_array_member (e, "provides", str_array (data, "provides"));
  json_object_set_array_member (e, "conflicts", str_array (data, "conflicts"));
  json_object_set_array_member (e, "legacy_names", str_array (data, "legacy_names"));
  json_object_set_object_member (e, "legacy_variant_map", str_map (data, "legacy_variant_map"));
  raw = cs_json_array (data, "variants");
  for (guint i = 0; raw && i < json_array_get_length (raw); i++)
    {
      JsonNode *n = json_array_get_element (raw, i);
      JsonObject *v, *out;
      g_autofree char *vid = NULL, *vname = NULL, *vdesc = NULL;
      if (!JSON_NODE_HOLDS_OBJECT (n))
        continue;
      v = json_node_get_object (n);
      if (!(vid = required_str (v, "id", error)) || !(vname = required_str (v, "name", error)))
        goto fail;
      vdesc = optional_str (v, "description", "");
      out = json_object_new ();
      json_object_set_string_member (out, "id", vid);
      json_object_set_string_member (out, "name", vname);
      json_object_set_string_member (out, "description", vdesc);
      json_object_set_boolean_member (out, "recommended", truthy (json_object_get_member (v, "recommended")));
      json_array_add_object_element (variants, out);
    }
  raw = cs_json_array (data, "releases");
  for (guint i = 0; raw && i < json_array_get_length (raw); i++)
    {
      JsonNode *n = json_array_get_element (raw, i);
      JsonObject *rel;
      if (!JSON_NODE_HOLDS_OBJECT (n))
        continue;
      rel = normalize_release (json_node_get_object (n), error);
      if (!rel)
        goto fail;
      json_array_add_object_element (releases, rel);
    }
  return e;

fail:
  json_object_unref (e);
  return NULL;
}

static gint
category_cmp (gconstpointer a, gconstpointer b)
{
  JsonObject *x = *(JsonObject **) a, *y = *(JsonObject **) b;
  gint64 ox = json_object_get_int_member (x, "order"), oy = json_object_get_int_member (y, "order");

  if (ox != oy)
    return ox < oy ? -1 : 1;
  return g_strcmp0 (cs_json_str (x, "id", ""), cs_json_str (y, "id", ""));
}

static CsCatalog *
catalog_index (JsonNode *root)
{
  CsCatalog *c = g_new0 (CsCatalog, 1);
  JsonObject *obj = json_node_get_object (root);
  JsonArray *cats = cs_json_array (obj, "categories");
  JsonArray *exts = cs_json_array (obj, "extensions");

  c->refs = 1;
  c->root = root;
  c->categories = g_ptr_array_new ();
  c->extensions = g_ptr_array_new ();
  c->by_id = g_hash_table_new (g_str_hash, g_str_equal);
  c->cat_by_id = g_hash_table_new (g_str_hash, g_str_equal);
  c->legacy = g_hash_table_new (g_str_hash, g_str_equal);
  c->legacy_variant = g_hash_table_new (g_str_hash, g_str_equal);
  for (guint i = 0; cats && i < json_array_get_length (cats); i++)
    {
      JsonObject *cat = json_array_get_object_element (cats, i);
      g_ptr_array_add (c->categories, cat);
      g_hash_table_insert (c->cat_by_id, (gpointer) cs_json_str (cat, "id", ""), cat);
    }
  for (guint i = 0; exts && i < json_array_get_length (exts); i++)
    {
      JsonObject *ext = json_array_get_object_element (exts, i);
      JsonObject *map = cs_json_object (ext, "legacy_variant_map");
      JsonArray *names = cs_json_array (ext, "legacy_names");
      g_ptr_array_add (c->extensions, ext);
      g_hash_table_insert (c->by_id, (gpointer) cs_ext_id (ext), ext);
      if (map)
        {
          JsonObjectIter iter;
          const char *k;
          JsonNode *v;
          json_object_iter_init (&iter, map);
          while (json_object_iter_next (&iter, &k, &v))
            {
              g_hash_table_insert (c->legacy, (gpointer) k, ext);
              g_hash_table_insert (c->legacy_variant, (gpointer) k, (gpointer) json_node_get_string (v));
            }
        }
      for (guint j = 0; names && j < json_array_get_length (names); j++)
        {
          const char *name = json_array_get_string_element (names, j);
          if (!g_hash_table_contains (c->legacy, name))
            g_hash_table_insert (c->legacy, (gpointer) name, ext);
        }
    }
  c->fingerprint = cs_json_to_string (root, FALSE);
  return c;
}

CsCatalog *
cs_catalog_new_empty (void)
{
  JsonObject *obj = json_object_new ();

  json_object_set_int_member (obj, "schema_version", 2);
  json_object_set_string_member (obj, "generated_at", "");
  json_object_set_array_member (obj, "categories", json_array_new ());
  json_object_set_array_member (obj, "extensions", json_array_new ());
  return catalog_index (object_node (obj));
}

CsCatalog *
cs_catalog_parse (JsonNode *raw_node, GError **error)
{
  JsonObject *raw, *obj;
  JsonArray *cats_in, *exts_in, *cats, *exts;
  g_autoptr(GPtrArray) sorted = g_ptr_array_new ();
  gint64 schema;

  if (!raw_node || !JSON_NODE_HOLDS_OBJECT (raw_node))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid extension catalog");
      return NULL;
    }
  raw = json_node_get_object (raw_node);
  schema = int_value (raw, "schema_version", 0);
  if (schema != 2)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                   "Unsupported extension catalog schema_version: %" G_GINT64_FORMAT, schema);
      return NULL;
    }
  obj = json_object_new ();
  json_object_set_int_member (obj, "schema_version", 2);
  {
    g_autofree char *generated = optional_str (raw, "generated_at", "");
    json_object_set_string_member (obj, "generated_at", generated);
  }
  cats = json_array_new ();
  exts = json_array_new ();
  json_object_set_array_member (obj, "categories", cats);
  json_object_set_array_member (obj, "extensions", exts);
  cats_in = cs_json_array (raw, "categories");
  for (guint i = 0; cats_in && i < json_array_get_length (cats_in); i++)
    {
      JsonNode *n = json_array_get_element (cats_in, i);
      JsonObject *c, *out;
      g_autofree char *id = NULL, *name = NULL, *desc = NULL, *icon = NULL;
      if (!JSON_NODE_HOLDS_OBJECT (n))
        continue;
      c = json_node_get_object (n);
      if (!(id = required_str (c, "id", error)) || !(name = required_str (c, "name", error)))
        {
          json_object_unref (obj);
          return NULL;
        }
      desc = optional_str (c, "description", "");
      icon = optional_str (c, "icon", "addon-symbolic");
      out = json_object_new ();
      json_object_set_string_member (out, "id", id);
      json_object_set_string_member (out, "name", name);
      json_object_set_string_member (out, "description", desc);
      json_object_set_string_member (out, "icon", icon);
      json_object_set_int_member (out, "order", int_value (c, "order", 999));
      g_ptr_array_add (sorted, out);
    }
  g_ptr_array_sort (sorted, category_cmp);
  for (guint i = 0; i < sorted->len; i++)
    json_array_add_object_element (cats, sorted->pdata[i]);
  exts_in = cs_json_array (raw, "extensions");
  for (guint i = 0; exts_in && i < json_array_get_length (exts_in); i++)
    {
      JsonNode *n = json_array_get_element (exts_in, i);
      JsonObject *ext;
      if (!JSON_NODE_HOLDS_OBJECT (n))
        continue;
      ext = normalize_extension (json_node_get_object (n), error);
      if (!ext)
        {
          json_object_unref (obj);
          return NULL;
        }
      json_array_add_object_element (exts, ext);
    }
  return catalog_index (object_node (obj));
}

CsCatalog *
cs_catalog_ref (CsCatalog *c)
{
  c->refs++;
  return c;
}

void
cs_catalog_unref (CsCatalog *c)
{
  if (!c || --c->refs > 0)
    return;
  g_ptr_array_unref (c->categories);
  g_ptr_array_unref (c->extensions);
  g_hash_table_unref (c->by_id);
  g_hash_table_unref (c->cat_by_id);
  g_hash_table_unref (c->legacy);
  g_hash_table_unref (c->legacy_variant);
  json_node_unref (c->root);
  g_free (c->fingerprint);
  g_free (c);
}

CsCatalog *
cs_catalog_with_release_hooks (CsCatalog *catalog, const char *ext_id, const char *release_id,
                               JsonObject *hooks)
{
  JsonNode *copy = json_node_copy (catalog->root);
  JsonArray *exts = cs_json_array (json_node_get_object (copy), "extensions");

  for (guint i = 0; exts && i < json_array_get_length (exts); i++)
    {
      JsonObject *ext = json_array_get_object_element (exts, i);
      JsonArray *releases;
      if (g_strcmp0 (cs_ext_id (ext), ext_id) != 0)
        continue;
      releases = cs_ext_releases (ext);
      for (guint j = 0; j < json_array_get_length (releases); j++)
        {
          JsonObject *rel = json_array_get_object_element (releases, j);
          g_autofree char *old = NULL, *new = NULL;
          JsonArray *settings;
          JsonObject *props = cs_json_object (hooks, "props");
          if (g_strcmp0 (cs_json_str (rel, "id", ""), release_id) != 0)
            continue;
          old = cs_object_fingerprint (cs_rel_hooks (rel));
          new = cs_object_fingerprint (hooks);
          if (g_str_equal (old, new))
            continue;
          settings = cs_json_array (rel, "settings");
          /* settings whose default is no longer a choice go away */
          for (guint k = 0; settings && k < json_array_get_length (settings); k++)
            {
              JsonObject *item = json_array_get_object_element (settings, k);
              const char *prop = cs_json_str (item, "property", "");
              if (!json_object_has_member (props, prop) ||
                  !array_has (cs_json_array (item, "choices"), cs_json_str (props, prop, "")))
                {
                  json_object_set_array_member (rel, "settings", json_array_new ());
                  break;
                }
            }
          json_object_set_object_member (rel, "hooks", json_object_ref (hooks));
        }
    }
  return catalog_index (copy);
}

/* ---- Accessors ------------------------------------------------------------------------ */

const char *cs_ext_id (JsonObject *ext) { return cs_json_str (ext, "id", ""); }
const char *cs_ext_name (JsonObject *ext) { return cs_json_str (ext, "name", ""); }
JsonArray *cs_ext_releases (JsonObject *ext) { return cs_json_array (ext, "releases"); }
JsonArray *cs_ext_variants (JsonObject *ext) { return cs_json_array (ext, "variants"); }

JsonObject *
cs_ext_variant (JsonObject *ext, const char *variant_id)
{
  JsonArray *variants = cs_ext_variants (ext);

  if (!variant_id)
    return NULL;
  for (guint i = 0; variants && i < json_array_get_length (variants); i++)
    {
      JsonObject *v = json_array_get_object_element (variants, i);
      if (g_strcmp0 (cs_json_str (v, "id", ""), variant_id) == 0)
        return v;
    }
  return NULL;
}

JsonObject *
cs_ext_release (JsonObject *ext, const char *release_id)
{
  JsonArray *releases = cs_ext_releases (ext);

  for (guint i = 0; releases && i < json_array_get_length (releases); i++)
    {
      JsonObject *r = json_array_get_object_element (releases, i);
      if (g_strcmp0 (cs_json_str (r, "id", ""), release_id) == 0)
        return r;
    }
  return NULL;
}

const char *
cs_rel_variant (JsonObject *release)
{
  return cs_json_str (release, "variant", NULL);
}

GPtrArray *
cs_ext_releases_for_variant (JsonObject *ext, const char *variant_id)
{
  JsonArray *releases = cs_ext_releases (ext);
  GPtrArray *out = g_ptr_array_new ();

  for (guint i = 0; releases && i < json_array_get_length (releases); i++)
    {
      JsonObject *r = json_array_get_object_element (releases, i);
      if (!variant_id || g_strcmp0 (cs_rel_variant (r), variant_id) == 0)
        g_ptr_array_add (out, r);
    }
  return out;
}

/* ---- Installed records ---------------------------------------------------------------- */

JsonObject *
cs_record_normalize (JsonObject *data, GError **error)
{
  JsonObject *r = json_object_new ();
  g_autofree char *ext_id = required_str (data, "extension_id", error);
  g_autofree char *release_id = NULL, *version = NULL, *minimum = NULL;
  JsonObject *hooks;
  JsonArray *settings;

  if (!ext_id || !(release_id = required_str (data, "release_id", error)) ||
      !(version = required_str (data, "version", error)))
    goto fail;
  hooks = cs_hooks_normalize (json_object_get_member (data, "hooks"), error);
  if (!hooks)
    goto fail;
  minimum = minimum_version (data);
  json_object_set_int_member (r, "schema_version", 2);
  json_object_set_string_member (r, "extension_id", ext_id);
  json_object_set_string_member (r, "release_id", release_id);
  json_object_set_string_member (r, "version", version);
  if (truthy (json_object_get_member (data, "variant")))
    {
      g_autofree char *v = value_str (json_object_get_member (data, "variant"));
      json_object_set_string_member (r, "variant", v);
    }
  else
    json_object_set_null_member (r, "variant");
  {
    g_autofree char *package = optional_str (data, "package_name", ext_id);
    json_object_set_string_member (r, "package_name", package);
  }
  json_object_set_array_member (r, "installed_files", str_array (data, "installed_files"));
  json_object_set_array_member (r, "props", str_array (data, "props"));
  json_object_set_array_member (r, "provides", str_array (data, "provides"));
  json_object_set_array_member (r, "conflicts", str_array (data, "conflicts"));
  json_object_set_object_member (r, "hooks", hooks);
  json_object_set_int_member (r, "installed_at", int_value (data, "installed_at", 0));
  if (truthy (json_object_get_member (data, "legacy_dir_name")))
    {
      g_autofree char *d = value_str (json_object_get_member (data, "legacy_dir_name"));
      json_object_set_string_member (r, "legacy_dir_name", d);
    }
  else
    json_object_set_null_member (r, "legacy_dir_name");
  {
    g_autofree char *gpu = optional_str (data, "gpu_driver", "");
    json_object_set_string_member (r, "gpu_driver", gpu);
  }
  if (*minimum)
    json_object_set_string_member (r, "min_helper", minimum);
  settings = parse_settings (data, minimum, cs_json_object (hooks, "props"));
  if (json_array_get_length (settings))
    json_object_set_array_member (r, "settings", settings);
  else
    json_array_unref (settings);
  return r;

fail:
  json_object_unref (r);
  return NULL;
}

static JsonArray *
split_tokens (JsonObject *desc, const char *key)
{
  JsonArray *in = cs_json_array (desc, key);
  JsonArray *out = json_array_new ();

  for (guint i = 0; in && i < json_array_get_length (in); i++)
    {
      g_autofree char *s = value_str (json_array_get_element (in, i));
      g_auto(GStrv) tokens = g_strsplit_set (s, " \t\n", -1);
      for (int j = 0; tokens[j]; j++)
        if (*tokens[j])
          json_array_add_string_element (out, g_str_equal (tokens[j], "arm_translaton") ? "arm_translation" : tokens[j]);
    }
  return out;
}

static JsonArray *
fix_translation (JsonArray *in)
{
  JsonArray *out = json_array_new ();

  for (guint i = 0; in && i < json_array_get_length (in); i++)
    {
      const char *s = json_array_get_string_element (in, i);
      json_array_add_string_element (out, g_strcmp0 (s, "arm_translaton") == 0 ? "arm_translation" : s);
    }
  return out;
}

JsonObject *
cs_record_from_legacy (JsonObject *desc, const char *dir_name, CsCatalog *catalog, JsonNode *legacy_hooks)
{
  g_autofree char *legacy_name = optional_str (desc, "name", dir_name);
  g_autofree char *version = optional_str (desc, "version", "unknown");
  g_autofree char *release_id = NULL, *ext_id = NULL;
  g_autoptr(GError) error = NULL;
  JsonObject *ext = g_hash_table_lookup (catalog->legacy, legacy_name);
  const char *variant = NULL;
  JsonObject *r, *hooks;
  JsonArray *provides, *conflicts;

  hooks = cs_hooks_normalize (legacy_hooks, &error);
  if (!hooks)
    {
      g_warning ("Skipping unreadable legacy record %s: %s", dir_name, error->message);
      return NULL;
    }
  if (ext)
    {
      variant = g_hash_table_lookup (catalog->legacy_variant, legacy_name);
      ext_id = g_strdup (cs_ext_id (ext));
      release_id = variant ? g_strdup_printf ("%s/%s", variant, version) : g_strdup (version);
      provides = fix_translation (cs_json_array (ext, "provides"));
      conflicts = fix_translation (cs_json_array (ext, "conflicts"));
    }
  else
    {
      ext_id = g_ascii_strdown (legacy_name, -1);
      release_id = g_strdup (version);
      provides = split_tokens (desc, "provides");
      conflicts = split_tokens (desc, "conflicts");
    }
  r = json_object_new ();
  json_object_set_int_member (r, "schema_version", 2);
  json_object_set_string_member (r, "extension_id", ext_id);
  json_object_set_string_member (r, "release_id", release_id);
  json_object_set_string_member (r, "version", version);
  if (variant)
    json_object_set_string_member (r, "variant", variant);
  else
    json_object_set_null_member (r, "variant");
  json_object_set_string_member (r, "package_name", legacy_name);
  json_object_set_array_member (r, "installed_files", str_array (desc, "installed_files"));
  json_object_set_array_member (r, "props", str_array (desc, "props"));
  json_object_set_array_member (r, "provides", provides);
  json_object_set_array_member (r, "conflicts", conflicts);
  json_object_set_object_member (r, "hooks", hooks);
  json_object_set_int_member (r, "installed_at", 0);
  json_object_set_string_member (r, "legacy_dir_name", dir_name);
  json_object_set_string_member (r, "gpu_driver", "");
  return r;
}

/* ---- Resolver ----------------------------------------------------------------------------- */

void
cs_compat_free (CsCompat *c)
{
  if (!c)
    return;
  g_free (c->helper_error);
  g_ptr_array_unref (c->messages);
  g_free (c);
}

gboolean
cs_compat_ok (CsCompat *c)
{
  return c->arch_ok && c->android_ok && !*c->helper_error;
}

CsCompat *
cs_check_compat (JsonObject *release, const char *arch, const char *android)
{
  CsCompat *c = g_new0 (CsCompat, 1);
  JsonArray *archs = cs_json_array (release, "arch");
  JsonArray *versions = cs_json_array (release, "android_versions");

  c->messages = g_ptr_array_new_with_free_func (g_free);
  c->helper_error = cs_helper_requirement (cs_json_str (release, "min_helper", ""));
  if (*c->helper_error)
    g_ptr_array_add (c->messages, g_strdup (c->helper_error));
  c->arch_ok = TRUE;
  if (archs && json_array_get_length (archs) && arch && *arch && !array_has (archs, arch))
    {
      g_auto(GStrv) list = cs_json_strv (release, "arch");
      g_autofree char *joined = g_strjoinv (", ", list);
      c->arch_ok = FALSE;
      g_ptr_array_add (c->messages, cs_fmt (S_("Hardware architecture mismatch. Supported: {0}, Current: {1}"),
                                            "0", joined, "1", arch, NULL));
    }
  c->android_ok = TRUE;
  if (versions && json_array_get_length (versions) && android && *android && !array_has (versions, android))
    {
      g_auto(GStrv) list = cs_json_strv (release, "android_versions");
      g_autofree char *joined = g_strjoinv (", ", list);
      c->android_ok = FALSE;
      g_ptr_array_add (c->messages, cs_fmt (S_("Android version mismatch. Supported: {0}, Current: {1}"),
                                            "0", joined, "1", android, NULL));
    }
  return c;
}

gboolean
cs_has_compatible (JsonObject *ext, const char *arch, const char *android, const char *variant)
{
  g_autoptr(GPtrArray) releases = cs_ext_releases_for_variant (ext, variant);

  for (guint i = 0; i < releases->len; i++)
    {
      g_autoptr(CsCompat) c = cs_check_compat (releases->pdata[i], arch, android);
      if (cs_compat_ok (c))
        return TRUE;
    }
  return FALSE;
}

JsonObject *
cs_recommend_variant (JsonObject *ext, const char *arch, const char *android)
{
  JsonArray *variants = cs_ext_variants (ext);
  guint n = variants ? json_array_get_length (variants) : 0;

  if (!n)
    return NULL;
  for (guint i = 0; i < n; i++)
    {
      JsonObject *v = json_array_get_object_element (variants, i);
      if (json_object_get_boolean_member_with_default (v, "recommended", FALSE) &&
          cs_has_compatible (ext, arch, android, cs_json_str (v, "id", "")))
        return v;
    }
  for (guint i = 0; i < n; i++)
    {
      JsonObject *v = json_array_get_object_element (variants, i);
      if (cs_has_compatible (ext, arch, android, cs_json_str (v, "id", "")))
        return v;
    }
  for (guint i = 0; i < n; i++)
    {
      JsonObject *v = json_array_get_object_element (variants, i);
      if (json_object_get_boolean_member_with_default (v, "recommended", FALSE))
        return v;
    }
  return json_array_get_object_element (variants, 0);
}

JsonObject *
cs_recommend_release (JsonObject *ext, const char *arch, const char *android, const char *variant)
{
  const char *effective = variant;
  g_autoptr(GPtrArray) candidates = NULL;
  JsonObject *fallback = NULL;
  JsonArray *variants = cs_ext_variants (ext);

  if (!effective && variants && json_array_get_length (variants))
    {
      JsonObject *v = cs_recommend_variant (ext, arch, android);
      effective = v ? cs_json_str (v, "id", NULL) : NULL;
    }
  candidates = cs_ext_releases_for_variant (ext, effective);
  for (guint i = 0; i < candidates->len; i++)
    {
      g_autoptr(CsCompat) c = cs_check_compat (candidates->pdata[i], arch, android);
      if (cs_compat_ok (c))
        return candidates->pdata[i];
      if (!*c->helper_error && !fallback)
        fallback = candidates->pdata[i];
    }
  return fallback;
}

void
cs_conflict_free (CsConflict *c)
{
  g_free (c->extension_id);
  g_free (c->display_name);
  g_free (c->installed_version);
  g_free (c->installed_variant);
  g_ptr_array_unref (c->reasons);
  g_free (c);
}

static gint
str_cmp (gconstpointer a, gconstpointer b)
{
  return g_strcmp0 (*(const char **) a, *(const char **) b);
}

GPtrArray *
cs_detect_conflicts (JsonObject *ext, GHashTable *installed, CsCatalog *catalog)
{
  GPtrArray *out = g_ptr_array_new_with_free_func ((GDestroyNotify) cs_conflict_free);
  g_autoptr(GHashTable) target_provides = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr(GHashTable) target_conflicts = g_hash_table_new (g_str_hash, g_str_equal);
  JsonArray *a;
  GHashTableIter iter;
  gpointer key, value;
  g_autoptr(GPtrArray) ids = g_ptr_array_new ();

  g_hash_table_add (target_provides, (gpointer) cs_ext_id (ext));
  a = cs_json_array (ext, "provides");
  for (guint i = 0; a && i < json_array_get_length (a); i++)
    g_hash_table_add (target_provides, (gpointer) json_array_get_string_element (a, i));
  a = cs_json_array (ext, "conflicts");
  for (guint i = 0; a && i < json_array_get_length (a); i++)
    g_hash_table_add (target_conflicts, (gpointer) json_array_get_string_element (a, i));

  /* the installed map in a stable order (records are loaded sorted) */
  g_hash_table_iter_init (&iter, installed);
  while (g_hash_table_iter_next (&iter, &key, &value))
    g_ptr_array_add (ids, key);
  g_ptr_array_sort (ids, str_cmp);
  for (guint n = 0; n < ids->len; n++)
    {
      JsonObject *inst = g_hash_table_lookup (installed, ids->pdata[n]);
      g_autoptr(GHashTable) inst_provides = g_hash_table_new (g_str_hash, g_str_equal);
      g_autoptr(GHashTable) reasons = g_hash_table_new (g_str_hash, g_str_equal);
      g_autoptr(GList) keys = NULL;
      CsConflict *c;
      JsonObject *inst_ext;

      if (g_str_equal (ids->pdata[n], cs_ext_id (ext)))
        continue;
      g_hash_table_add (inst_provides, (gpointer) cs_json_str (inst, "extension_id", ""));
      g_hash_table_add (inst_provides, (gpointer) cs_json_str (inst, "package_name", ""));
      a = cs_json_array (inst, "provides");
      for (guint i = 0; a && i < json_array_get_length (a); i++)
        g_hash_table_add (inst_provides, (gpointer) json_array_get_string_element (a, i));
      g_hash_table_iter_init (&iter, target_conflicts);
      while (g_hash_table_iter_next (&iter, &key, NULL))
        if (g_hash_table_contains (inst_provides, key))
          g_hash_table_add (reasons, key);
      a = cs_json_array (inst, "conflicts");
      for (guint i = 0; a && i < json_array_get_length (a); i++)
        if (g_hash_table_contains (target_provides, json_array_get_string_element (a, i)))
          g_hash_table_add (reasons, (gpointer) json_array_get_string_element (a, i));
      if (!g_hash_table_size (reasons))
        continue;
      c = g_new0 (CsConflict, 1);
      c->extension_id = g_strdup (cs_json_str (inst, "extension_id", ""));
      inst_ext = g_hash_table_lookup (catalog->by_id, c->extension_id);
      c->display_name = g_strdup (inst_ext ? cs_ext_name (inst_ext) : cs_json_str (inst, "package_name", ""));
      c->installed_version = g_strdup (cs_json_str (inst, "version", ""));
      c->installed_variant = g_strdup (cs_json_str (inst, "variant", NULL));
      c->reasons = g_ptr_array_new_with_free_func (g_free);
      keys = g_hash_table_get_keys (reasons);
      for (GList *l = keys; l; l = l->next)
        g_ptr_array_add (c->reasons, g_strdup (l->data));
      g_ptr_array_sort (c->reasons, str_cmp);
      g_ptr_array_add (out, c);
    }
  return out;
}

JsonObject *
cs_find_update (JsonObject *ext, JsonObject *record, const char *arch, const char *android, gboolean include_blocked)
{
  const char *variant = cs_json_str (record, "variant", NULL);
  g_autoptr(GPtrArray) releases = cs_ext_releases_for_variant (ext, variant);
  JsonObject *blocked = NULL;

  for (guint i = 0; i < releases->len; i++)
    {
      JsonObject *rel = releases->pdata[i];
      g_autoptr(CsCompat) c = NULL;
      if (g_strcmp0 (cs_json_str (rel, "id", ""), cs_json_str (record, "release_id", "")) == 0)
        break;
      if (g_strcmp0 (cs_rel_variant (rel), variant) != 0)
        continue;
      c = cs_check_compat (rel, arch, android);
      if (cs_compat_ok (c))
        return rel;
      if (c->arch_ok && c->android_ok && !blocked)
        blocked = rel;
    }
  return include_blocked ? blocked : NULL;
}

static CsOpKind
classify (JsonObject *ext, JsonObject *target, JsonObject *existing)
{
  g_autoptr(GPtrArray) same = NULL;
  int existing_index = -1, target_index = -1;

  if (!existing)
    return CS_OP_INSTALL;
  if (g_strcmp0 (cs_json_str (existing, "release_id", ""), cs_json_str (target, "id", "")) == 0)
    return CS_OP_REINSTALL;
  if (g_strcmp0 (cs_json_str (existing, "variant", NULL), cs_rel_variant (target)) != 0)
    return CS_OP_SWITCH_VARIANT;
  same = cs_ext_releases_for_variant (ext, cs_rel_variant (target));
  for (guint i = 0; i < same->len; i++)
    {
      const char *id = cs_json_str (same->pdata[i], "id", "");
      if (existing_index < 0 && g_strcmp0 (id, cs_json_str (existing, "release_id", "")) == 0)
        existing_index = i;
      if (target_index < 0 && g_strcmp0 (id, cs_json_str (target, "id", "")) == 0)
        target_index = i;
    }
  if (existing_index >= 0 && target_index >= 0)
    return target_index < existing_index ? CS_OP_UPGRADE : CS_OP_DOWNGRADE;
  return CS_OP_UPGRADE;
}

void
cs_plan_free (CsPlan *plan)
{
  if (!plan)
    return;
  g_clear_pointer (&plan->extension, json_object_unref);
  g_clear_pointer (&plan->release, json_object_unref);
  g_clear_pointer (&plan->existing, json_object_unref);
  g_ptr_array_unref (plan->conflicts);
  cs_compat_free (plan->compat);
  g_ptr_array_unref (plan->notices);
  g_free (plan);
}

CsPlan *
cs_plan_install_new (JsonObject *ext, JsonObject *release, GHashTable *installed, CsCatalog *catalog,
                     const char *arch, const char *android)
{
  CsPlan *plan = g_new0 (CsPlan, 1);
  JsonObject *existing = g_hash_table_lookup (installed, cs_ext_id (ext));
  JsonObject *notices = cs_json_object (cs_rel_hooks (release), "notices");
  const char *notice;

  plan->extension = json_object_ref (ext);
  plan->release = json_object_ref (release);
  plan->existing = existing ? json_object_ref (existing) : NULL;
  plan->kind = classify (ext, release, existing);
  plan->conflicts = cs_detect_conflicts (ext, installed, catalog);
  plan->compat = cs_check_compat (release, arch, android);
  plan->notices = g_ptr_array_new_with_free_func (g_free);
  if (plan->kind == CS_OP_INSTALL)
    notice = cs_json_str (notices, "post_install", NULL);
  else
    {
      notice = cs_json_str (notices, "post_upgrade", NULL);
      if (!notice)
        notice = cs_json_str (notices, "post_install", NULL);
    }
  if (notice)
    g_ptr_array_add (plan->notices, g_strdup (notice));
  return plan;
}

CsPlan *
cs_plan_uninstall_new (JsonObject *ext, JsonObject *record)
{
  CsPlan *plan = g_new0 (CsPlan, 1);
  JsonObject *notices = cs_json_object (cs_rel_hooks (record), "notices");
  const char *notice = cs_json_str (notices, "post_remove", NULL);

  if (ext)
    plan->extension = json_object_ref (ext);
  else
    {
      plan->extension = json_object_new ();
      json_object_set_string_member (plan->extension, "id", cs_json_str (record, "extension_id", ""));
      json_object_set_string_member (plan->extension, "name", cs_json_str (record, "package_name", ""));
      json_object_set_string_member (plan->extension, "category", "other");
    }
  plan->existing = json_object_ref (record);
  plan->kind = CS_OP_UNINSTALL;
  plan->conflicts = g_ptr_array_new_with_free_func ((GDestroyNotify) cs_conflict_free);
  plan->notices = g_ptr_array_new_with_free_func (g_free);
  if (notice)
    g_ptr_array_add (plan->notices, g_strdup (notice));
  return plan;
}

char *
cs_plan_fingerprint (CsPlan *plan)
{
  GString *s = g_string_new (cs_op_kind_name (plan->kind));
  g_autofree char *ext = cs_object_fingerprint (plan->extension);
  g_autofree char *rel = cs_object_fingerprint (plan->release);
  g_autofree char *existing = cs_object_fingerprint (plan->existing);

  g_string_append_printf (s, "\n%s\n%s\n%s\n", ext, rel, existing);
  for (guint i = 0; i < plan->conflicts->len; i++)
    {
      CsConflict *c = plan->conflicts->pdata[i];
      g_string_append_printf (s, "%s|%s|%s|%s|", c->extension_id, c->display_name, c->installed_version,
                              c->installed_variant ? c->installed_variant : "");
      for (guint j = 0; j < c->reasons->len; j++)
        g_string_append_printf (s, "%s,", (char *) c->reasons->pdata[j]);
      g_string_append_c (s, '\n');
    }
  if (plan->compat)
    {
      g_string_append_printf (s, "%d%d%s\n", plan->compat->arch_ok, plan->compat->android_ok, plan->compat->helper_error);
      for (guint i = 0; i < plan->compat->messages->len; i++)
        g_string_append_printf (s, "%s\n", (char *) plan->compat->messages->pdata[i]);
    }
  for (guint i = 0; i < plan->notices->len; i++)
    g_string_append_printf (s, "%s\n", (char *) plan->notices->pdata[i]);
  return g_string_free (s, FALSE);
}

/* ---- Execution plan ----------------------------------------------------------------------- */

void
cs_exec_plan_free (CsExecPlan *plan)
{
  if (!plan)
    return;
  json_array_unref (plan->pre_runtime);
  json_array_unref (plan->host);
  json_array_unref (plan->post_runtime);
  g_free (plan);
}

static CsExecPlan *
exec_plan_new (void)
{
  CsExecPlan *plan = g_new0 (CsExecPlan, 1);
  plan->pre_runtime = json_array_new ();
  plan->host = json_array_new ();
  plan->post_runtime = json_array_new ();
  return plan;
}

typedef struct {
  const char *startdir, *pkgdir, *srcdir;
} Vars;

static gboolean
expand_cb (const GMatchInfo *match, GString *result, gpointer data)
{
  const Vars *vars = data;
  g_autofree char *a = g_match_info_fetch (match, 1);
  g_autofree char *b = g_match_info_fetch (match, 2);
  const char *key = a && *a ? a : b;
  const char *value = NULL;

  if (vars)
    {
      if (g_strcmp0 (key, "startdir") == 0) value = vars->startdir;
      else if (g_strcmp0 (key, "pkgdir") == 0) value = vars->pkgdir;
      else if (g_strcmp0 (key, "srcdir") == 0) value = vars->srcdir;
    }
  if (value)
    g_string_append (result, value);
  else
    {
      g_autofree char *whole = g_match_info_fetch (match, 0);
      g_string_append (result, whole);
    }
  return FALSE;
}

static char *
expand_vars (JsonNode *value, const Vars *vars)
{
  g_autofree char *s = value_str (value);
  g_autoptr(GRegex) re = g_regex_new ("\\$\\{(\\w+)\\}|\\$(\\w+)", 0, 0, NULL);
  return g_regex_replace_eval (re, s, -1, 0, 0, expand_cb, (gpointer) vars, NULL);
}

static JsonArray *
expand_list (JsonNode *args, const Vars *vars)
{
  JsonArray *out = json_array_new ();

  if (args && JSON_NODE_HOLDS_ARRAY (args))
    for (guint i = 0; i < json_array_get_length (json_node_get_array (args)); i++)
      {
        g_autofree char *s = expand_vars (json_array_get_element (json_node_get_array (args), i), vars);
        json_array_add_string_element (out, s);
      }
  return out;
}

/* One hook phase split into host steps and steps run inside Android */
static void
resolve_steps (JsonArray *raw, const Vars *vars, JsonArray *host, JsonArray *runtime)
{
  for (guint i = 0; raw && i < json_array_get_length (raw); i++)
    {
      JsonNode *step_node = json_array_get_element (raw, i);
      JsonObjectIter iter;
      const char *action;
      JsonNode *args;

      if (!JSON_NODE_HOLDS_OBJECT (step_node))
        continue;
      json_object_iter_init (&iter, json_node_get_object (step_node));
      while (json_object_iter_next (&iter, &action, &args))
        {
          if (g_str_equal (action, "rm_overlay_rw") || g_str_equal (action, "rm_data"))
            {
              JsonArray *paths = expand_list (args, vars);
              if (json_array_get_length (paths))
                {
                  JsonObject *s = json_object_new ();
                  json_object_set_string_member (s, "action", action);
                  json_object_set_array_member (s, "paths", paths);
                  json_array_add_object_element (host, s);
                }
              else
                json_array_unref (paths);
            }
          else if (g_str_equal (action, "cp_to_data") && JSON_NODE_HOLDS_OBJECT (args))
            {
              JsonObject *a = json_node_get_object (args), *s = json_object_new ();
              g_autofree char *src = expand_vars (json_object_get_member (a, "src"), vars);
              g_autofree char *dest = expand_vars (json_object_get_member (a, "dest"), vars);
              json_object_set_string_member (s, "action", "cp_to_data");
              json_object_set_string_member (s, "src", src);
              json_object_set_string_member (s, "dest", dest);
              json_array_add_object_element (host, s);
            }
          else if (g_str_equal (action, "rm_apk") || g_str_equal (action, "clear_apk_data"))
            {
              JsonArray *apks = expand_list (args, vars);
              if (json_array_get_length (apks))
                {
                  JsonObject *s = json_object_new ();
                  json_object_set_string_member (s, "action", action);
                  json_object_set_array_member (s, "apks", apks);
                  json_array_add_object_element (runtime, s);
                }
              else
                json_array_unref (apks);
            }
          else
            g_warning ("Ignoring unknown hook action: %s", action);
        }
    }
}

static void
append_all (JsonArray *dest, JsonArray *src)
{
  for (guint i = 0; i < json_array_get_length (src); i++)
    json_array_add_element (dest, json_node_copy (json_array_get_element (src, i)));
}

static void
add_syscalls (GHashTable *set, JsonObject *hooks)
{
  JsonArray *a = cs_json_array (hooks, "seccomp_allow");
  for (guint i = 0; a && i < json_array_get_length (a); i++)
    g_hash_table_add (set, (gpointer) json_array_get_string_element (a, i));
}

static JsonObject *
seccomp_step (GHashTable *syscalls, GPtrArray *restore)
{
  JsonObject *s = json_object_new ();
  JsonArray *allow = json_array_new (), *back = json_array_new ();
  g_autoptr(GPtrArray) names = g_ptr_array_new ();
  GHashTableIter iter;
  gpointer key;

  g_hash_table_iter_init (&iter, syscalls);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    g_ptr_array_add (names, key);
  g_ptr_array_sort (names, str_cmp);
  for (guint i = 0; i < names->len; i++)
    {
      gboolean restored = FALSE;
      for (guint j = 0; restore && j < restore->len; j++)
        restored |= g_str_equal (restore->pdata[j], names->pdata[i]);
      json_array_add_string_element (restored ? back : allow, names->pdata[i]);
    }
  json_object_set_string_member (s, "action", "update_seccomp");
  json_object_set_array_member (s, "allow", allow);
  json_object_set_array_member (s, "restore", back);
  return s;
}

static void
add_manifest_removal (JsonArray *host, JsonObject *record)
{
  JsonArray *files = cs_json_array (record, "installed_files");
  JsonObject *s;

  if (!files || !json_array_get_length (files))
    return;
  s = json_object_new ();
  json_object_set_string_member (s, "action", "rm_overlay_manifest");
  json_object_set_array_member (s, "files", json_array_ref (files));
  json_array_add_object_element (host, s);
}

static void
add_props (GHashTable *set, JsonObject *record)
{
  JsonArray *a = cs_json_array (record, "props");
  for (guint i = 0; a && i < json_array_get_length (a); i++)
    g_hash_table_add (set, (gpointer) json_array_get_string_element (a, i));
}

static JsonObject *
upgrade_step (void)
{
  JsonObject *s = json_object_new ();
  json_object_set_string_member (s, "action", "upgrade_offline");
  return s;
}

CsExecPlan *
cs_exec_plan_install (CsOpKind kind, JsonObject *release, const char *startdir, const char *archive,
                      JsonObject *existing, GPtrArray *conflicting, GPtrArray *restore)
{
  CsExecPlan *plan = exec_plan_new ();
  g_autofree char *pkgdir = g_build_filename (startdir, "pkg", NULL);
  g_autofree char *srcdir = g_build_filename (startdir, "src", NULL);
  Vars vars = { startdir, pkgdir, srcdir };
  JsonObject *hooks = cs_rel_hooks (release);
  JsonObject *props_to_set = cs_json_object (hooks, "props");
  g_autoptr(GHashTable) props_to_remove = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr(GHashTable) syscalls = g_hash_table_new (g_str_hash, g_str_equal);
  gboolean upgrade_flow = kind != CS_OP_INSTALL && existing != NULL;
  g_autoptr(JsonArray) pre_host = json_array_new (), pre_rt = json_array_new ();
  g_autoptr(JsonArray) post_host = json_array_new (), post_rt = json_array_new ();

  for (guint i = 0; conflicting && i < conflicting->len; i++)
    {
      JsonObject *pkg = conflicting->pdata[i];
      JsonObject *h = cs_rel_hooks (pkg);
      g_autoptr(JsonArray) a = json_array_new (), b = json_array_new ();
      g_autoptr(JsonArray) c = json_array_new (), d = json_array_new ();
      resolve_steps (cs_json_array (h, "pre_remove"), NULL, a, b);
      resolve_steps (cs_json_array (h, "post_remove"), NULL, c, d);
      append_all (plan->pre_runtime, b);
      append_all (plan->pre_runtime, d);
      append_all (plan->host, a);
      add_manifest_removal (plan->host, pkg);
      append_all (plan->host, c);
      add_props (props_to_remove, pkg);
    }
  resolve_steps (cs_json_array (hooks, upgrade_flow ? "pre_upgrade" : "pre_install"), &vars, pre_host, pre_rt);
  resolve_steps (cs_json_array (hooks, upgrade_flow ? "post_upgrade" : "post_install"), &vars, post_host, post_rt);
  append_all (plan->pre_runtime, pre_rt);
  append_all (plan->host, pre_host);
  if (upgrade_flow)
    {
      add_manifest_removal (plan->host, existing);
      add_props (props_to_remove, existing);
    }
  {
    JsonObject *s = json_object_new ();
    json_object_set_string_member (s, "action", "extract_overlay");
    json_object_set_string_member (s, "archive", archive);
    json_array_add_object_element (plan->host, s);
  }
  add_syscalls (syscalls, hooks);
  if (existing)
    add_syscalls (syscalls, cs_rel_hooks (existing));
  for (guint i = 0; conflicting && i < conflicting->len; i++)
    add_syscalls (syscalls, cs_rel_hooks (conflicting->pdata[i]));
  if (g_hash_table_size (syscalls))
    json_array_add_object_element (plan->host, seccomp_step (syscalls, restore));

  {
    g_autoptr(GPtrArray) remove = g_ptr_array_new ();
    GHashTableIter iter;
    gpointer key;
    g_hash_table_iter_init (&iter, props_to_remove);
    while (g_hash_table_iter_next (&iter, &key, NULL))
      if (!json_object_has_member (props_to_set, key))
        g_ptr_array_add (remove, key);
    g_ptr_array_sort (remove, str_cmp);
    if (remove->len || json_object_get_size (props_to_set))
      {
        JsonObject *s = json_object_new ();
        JsonArray *rm = json_array_new ();
        JsonObject *preserve = json_object_new ();
        for (guint i = 0; i < remove->len; i++)
          json_array_add_string_element (rm, remove->pdata[i]);
        if (existing && g_strcmp0 (cs_json_str (existing, "variant", NULL), cs_rel_variant (release)) == 0)
          {
            JsonArray *old_settings = cs_json_array (existing, "settings");
            JsonArray *new_settings = cs_json_array (release, "settings");
            for (guint i = 0; new_settings && i < json_array_get_length (new_settings); i++)
              {
                JsonObject *item = json_array_get_object_element (new_settings, i);
                const char *prop = cs_json_str (item, "property", "");
                for (guint j = 0; old_settings && j < json_array_get_length (old_settings); j++)
                  {
                    JsonObject *old = json_array_get_object_element (old_settings, j);
                    if (g_strcmp0 (cs_json_str (old, "id", ""), cs_json_str (item, "id", "")) != 0 ||
                        g_strcmp0 (cs_json_str (old, "property", ""), prop) != 0 ||
                        !array_has (cs_json_array (existing, "props"), prop))
                      continue;
                    {
                      JsonArray *keep = json_array_new ();
                      JsonArray *choices = cs_json_array (item, "choices");
                      for (guint k = 0; choices && k < json_array_get_length (choices); k++)
                        if (array_has (cs_json_array (old, "choices"), json_array_get_string_element (choices, k)))
                          json_array_add_string_element (keep, json_array_get_string_element (choices, k));
                      json_object_set_array_member (preserve, prop, keep);
                    }
                  }
              }
          }
        json_object_set_string_member (s, "action", "set_props");
        json_object_set_object_member (s, "set", json_object_ref (props_to_set));
        json_object_set_array_member (s, "remove", rm);
        if (json_object_get_size (preserve))
          json_object_set_object_member (s, "preserve", preserve);
        else
          json_object_unref (preserve);
        json_array_add_object_element (plan->host, s);
        json_array_add_object_element (plan->host, upgrade_step ());
        plan->props_changed = TRUE;
      }
  }
  append_all (plan->host, post_host);
  append_all (plan->post_runtime, post_rt);
  return plan;
}

CsExecPlan *
cs_exec_plan_uninstall (JsonObject *record, GPtrArray *restore, GHashTable *config_changes)
{
  CsExecPlan *plan = exec_plan_new ();
  JsonObject *hooks = cs_rel_hooks (record);
  g_autoptr(JsonArray) pre_host = json_array_new (), pre_rt = json_array_new ();
  g_autoptr(JsonArray) post_host = json_array_new (), post_rt = json_array_new ();
  JsonArray *props = cs_json_array (record, "props");

  resolve_steps (cs_json_array (hooks, "pre_remove"), NULL, pre_host, pre_rt);
  resolve_steps (cs_json_array (hooks, "post_remove"), NULL, post_host, post_rt);
  append_all (plan->pre_runtime, pre_rt);
  append_all (plan->host, pre_host);
  add_manifest_removal (plan->host, record);
  {
    JsonArray *syscalls = cs_json_array (hooks, "seccomp_allow");
    if (syscalls && json_array_get_length (syscalls))
      {
        g_autoptr(GHashTable) set = g_hash_table_new (g_str_hash, g_str_equal);
        add_syscalls (set, hooks);
        json_array_add_object_element (plan->host, seccomp_step (set, restore));
      }
  }
  if ((props && json_array_get_length (props)) || (config_changes && g_hash_table_size (config_changes)))
    {
      JsonObject *s = json_object_new ();
      JsonArray *rm = json_array_new ();
      g_autoptr(GHashTable) unique = g_hash_table_new (g_str_hash, g_str_equal);
      g_autoptr(GPtrArray) sorted = g_ptr_array_new ();
      GHashTableIter iter;
      gpointer key, value;

      add_props (unique, record);
      g_hash_table_iter_init (&iter, unique);
      while (g_hash_table_iter_next (&iter, &key, NULL))
        g_ptr_array_add (sorted, key);
      g_ptr_array_sort (sorted, str_cmp);
      for (guint i = 0; i < sorted->len; i++)
        json_array_add_string_element (rm, sorted->pdata[i]);
      json_object_set_string_member (s, "action", "set_props");
      json_object_set_object_member (s, "set", json_object_new ());
      json_object_set_array_member (s, "remove", rm);
      if (config_changes && g_hash_table_size (config_changes))
        {
          JsonObject *config = json_object_new ();
          g_hash_table_iter_init (&iter, config_changes);
          while (g_hash_table_iter_next (&iter, &key, &value))
            json_object_set_string_member (config, key, value);
          json_object_set_object_member (s, "config", config);
        }
      json_array_add_object_element (plan->host, s);
      json_array_add_object_element (plan->host, upgrade_step ());
      plan->props_changed = TRUE;
    }
  append_all (plan->host, post_host);
  append_all (plan->post_runtime, post_rt);
  return plan;
}

/* ---- packages.xml (XML or Android binary XML) ---------------------------------------------- */

typedef struct {
  GHashTable *paths; /* package name -> codePath */
  int depth;
} XmlScan;

static void
xml_start (G_GNUC_UNUSED GMarkupParseContext *ctx, const char *element, const char **names,
           const char **values, gpointer data, G_GNUC_UNUSED GError **error)
{
  XmlScan *scan = data;

  if (scan->depth == 1 && g_str_equal (element, "package"))
    {
      const char *name = NULL, *code = "";
      for (int i = 0; names[i]; i++)
        {
          if (g_str_equal (names[i], "name"))
            name = values[i];
          else if (g_str_equal (names[i], "codePath"))
            code = values[i];
        }
      if (name && !g_hash_table_contains (scan->paths, name))
        g_hash_table_insert (scan->paths, g_strdup (name), g_strdup (code));
    }
  scan->depth++;
}

static void
xml_end (G_GNUC_UNUSED GMarkupParseContext *ctx, G_GNUC_UNUSED const char *element, gpointer data,
         G_GNUC_UNUSED GError **error)
{
  ((XmlScan *) data)->depth--;
}

/* ABX: the binary format Android 12+ uses for its XML files */
typedef struct {
  const guint8 *p, *end;
  GPtrArray *interned;
  gboolean error;
} Abx;

static guint
abx_u8 (Abx *a)
{
  if (a->p >= a->end) { a->error = TRUE; return 0; }
  return *a->p++;
}

static guint
abx_u16 (Abx *a)
{
  guint hi = abx_u8 (a), lo = abx_u8 (a);
  return (hi << 8) | lo;
}

static void
abx_skip (Abx *a, gsize n)
{
  if ((gsize) (a->end - a->p) < n) { a->error = TRUE; a->p = a->end; return; }
  a->p += n;
}

static char *
abx_raw (Abx *a)
{
  guint len = abx_u16 (a);
  char *s;

  if (a->error || (gsize) (a->end - a->p) < len)
    {
      a->error = TRUE;
      return g_strdup ("");
    }
  s = g_strndup ((const char *) a->p, len);
  a->p += len;
  return s;
}

static const char *
abx_interned (Abx *a)
{
  guint ref = abx_u16 (a);

  if (ref == 0xFFFF)
    {
      g_ptr_array_add (a->interned, abx_raw (a));
      return g_ptr_array_index (a->interned, a->interned->len - 1);
    }
  if (ref >= a->interned->len)
    {
      a->error = TRUE;
      return "";
    }
  return g_ptr_array_index (a->interned, ref);
}

/* value as text, or NULL when only skipped */
static char *
abx_value (Abx *a, guint type)
{
  switch (type)
    {
    case 1 << 4: return g_strdup ("null");
    case 12 << 4: return g_strdup ("true");
    case 13 << 4: return g_strdup ("false");
    case 6 << 4: case 7 << 4: case 10 << 4: abx_skip (a, 4); return NULL;
    case 8 << 4: case 9 << 4: case 11 << 4: abx_skip (a, 8); return NULL;
    case 2 << 4: return abx_raw (a);
    case 3 << 4: return g_strdup (abx_interned (a));
    case 4 << 4: case 5 << 4: abx_skip (a, abx_u16 (a)); return NULL;
    default: a->error = TRUE; return NULL;
    }
}

static gboolean
abx_scan (const guint8 *data, gsize length, GHashTable *paths)
{
  Abx a = { data + 4, data + length, g_ptr_array_new_with_free_func (g_free), FALSE };
  int depth = 0;
  gboolean in_package = FALSE;
  char *name = NULL, *code = NULL;

  /* header extension: values before START_DOCUMENT */
  while (!a.error && a.p < a.end && (*a.p & 0x0F) != 0)
    g_free (abx_value (&a, abx_u8 (&a) & 0xF0));
  while (!a.error && a.p < a.end)
    {
      guint token = abx_u8 (&a), kind = token & 0x0F, type = token & 0xF0;
      if (kind == 0)
        continue;
      if (kind == 1)
        break;
      if (kind == 2)
        {
          const char *tag;
          if (type != (3 << 4)) { a.error = TRUE; break; }
          tag = abx_interned (&a);
          if (in_package && name && !g_hash_table_contains (paths, name))
            g_hash_table_insert (paths, g_strdup (name), g_strdup (code ? code : ""));
          in_package = depth == 1 && g_str_equal (tag, "package");
          g_clear_pointer (&name, g_free);
          g_clear_pointer (&code, g_free);
          depth++;
        }
      else if (kind == 3)
        {
          abx_interned (&a);
          if (in_package && name && !g_hash_table_contains (paths, name))
            g_hash_table_insert (paths, g_strdup (name), g_strdup (code ? code : ""));
          in_package = FALSE;
          g_clear_pointer (&name, g_free);
          g_clear_pointer (&code, g_free);
          depth--;
        }
      else if (kind == 4)
        g_free (abx_raw (&a));
      else if (kind == 15)
        {
          const char *attr = abx_interned (&a);
          char *value = abx_value (&a, type);
          if (in_package && g_str_equal (attr, "name"))
            g_free (name), name = value;
          else if (in_package && g_str_equal (attr, "codePath"))
            g_free (code), code = value;
          else
            g_free (value);
        }
      else
        g_free (abx_value (&a, type));
    }
  g_free (name);
  g_free (code);
  g_ptr_array_unref (a.interned);
  return !a.error;
}

GPtrArray *
cs_apk_data_paths (const char *const *apks)
{
  g_autofree char *data_dir = cs_android_data_dir ();
  g_autofree char *path = g_build_filename (data_dir, "system", "packages.xml", NULL);
  g_autofree char *contents = NULL;
  gsize length = 0;
  g_autoptr(GHashTable) found = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  GPtrArray *out = g_ptr_array_new_with_free_func (g_free);
  g_autoptr(GError) error = NULL;

  if (!g_file_get_contents (path, &contents, &length, &error))
    {
      if (!g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
        g_warning ("Could not inspect %s for APK paths: %s", path, error->message);
      return out;
    }
  if (length >= 4 && memcmp (contents, "ABX\0", 4) == 0)
    {
      if (!abx_scan ((const guint8 *) contents, length, found))
        g_warning ("Could not inspect %s for APK paths: invalid ABX", path);
    }
  else
    {
      GMarkupParser parser = { xml_start, xml_end, NULL, NULL, NULL };
      XmlScan scan = { found, 0 };
      g_autoptr(GMarkupParseContext) ctx = g_markup_parse_context_new (&parser, 0, &scan, NULL);
      if (!g_markup_parse_context_parse (ctx, contents, length, &error) ||
          !g_markup_parse_context_end_parse (ctx, &error))
        g_warning ("Could not inspect %s for APK paths: %s", path, error->message);
    }
  for (int i = 0; apks && apks[i]; i++)
    {
      const char *code = g_hash_table_lookup (found, apks[i]);
      g_autofree char *p = NULL;
      if (!code || !g_str_has_prefix (code, "/data/app/") || strstr (code, "/../") || g_str_has_suffix (code, "/.."))
        continue;
      p = g_strdup (code);
      while (g_str_has_suffix (p, "/"))
        p[strlen (p) - 1] = '\0';
      if (g_str_equal (p, "/data/app"))
        continue;
      if (g_str_has_suffix (p, ".apk"))
        {
          char *slash = strrchr (p, '/');
          if (slash && slash != p + strlen ("/data/app"))
            *slash = '\0';
        }
      g_ptr_array_add (out, g_strdup (p + strlen ("/data/")));
    }
  return out;
}
