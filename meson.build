project('cocoon', 'c',
  version: '0.3.1',
  meson_version: '>= 1.0',
  license: 'GPL-3.0-or-later',
  default_options: ['warning_level=2', 'c_std=gnu11'],
)

i18n = import('i18n')
app_id = 'io.github.aquilescbt.Cocoon'

gtk_dep = dependency('gtk4', version: '>= 4.22')
adw_dep = dependency('libadwaita-1', version: '>= 1.8')
casilda_dep = dependency('casilda-1.0')

conf = configuration_data()
conf.set_quoted('COCOON_VERSION', meson.project_version())
conf.set_quoted('COCOON_CASILDA_VERSION', casilda_dep.version())
conf.set_quoted('WLROOTS_VERSION', get_option('wlroots_version'))
conf.set_quoted('GETTEXT_PACKAGE', meson.project_name())
conf.set_quoted('LOCALEDIR', get_option('prefix') / get_option('localedir'))
# Debug builds can open pages and press buttons from the environment, for tests
conf.set('CS_TEST_HOOKS', get_option('buildtype') == 'debug')
configure_file(output: 'cocoon-config.h', configuration: conf)

# The Casilda copy with graphics offload lives outside the system library path
private_libdir = get_option('prefix') / get_option('libdir') / 'cocoon'

settings_sources = files(
  'src/settings/cs-util.c',
  'src/settings/cs-model.c',
  'src/settings/cs-window.c',
  'src/settings/cs-details.c',
  'src/settings/cs-gsf.c',
  'src/settings/cs-system.c',
  'src/settings/cs-scripts.c',
  'src/settings/cs-ext-catalog.c',
  'src/settings/cs-ext-manager.c',
  'src/settings/cs-ext-ui.c',
  'src/settings/cs-ext-detail.c',
)
settings_deps = [
  dependency('json-glib-1.0'),
  dependency('libsoup-3.0'),
  dependency('yaml-0.1'),
  dependency('vte-2.91-gtk4'),
]

executable('cocoon', ['src/cocoon.c', settings_sources],
  dependencies: [gtk_dep, adw_dep, casilda_dep, settings_deps],
  install: true,
  install_rpath: private_libdir,
)

i18n.merge_file(
  input: 'data' / app_id + '.desktop.in',
  output: app_id + '.desktop',
  type: 'desktop',
  po_dir: 'po',
  install: true,
  install_dir: get_option('datadir') / 'applications',
)
# The application icon, at every size (data/icons/io.github.aquilescbt.Cocoon.png
# is the 512 px original the others are scaled from)
foreach size : ['16', '24', '32', '48', '64', '128', '256', '512']
  install_data('data' / 'icons' / 'hicolor' / size + 'x' + size / 'apps' / app_id + '.png',
    install_dir: get_option('datadir') / 'icons' / 'hicolor' / size + 'x' + size / 'apps')
endforeach

# Cocoon Settings data: the devices to imitate and the scripts
install_subdir('data' / 'settings', install_dir: get_option('datadir') / 'cocoon')

subdir('po')
subdir('po-settings')
