project('libfprint', [ 'c', 'cpp' ],
    version: '1.94.5',
    license: 'LGPLv2.1+',
    default_options: [
        'buildtype=debugoptimized',
        'warning_level=1',
        'c_std=gnu99',
    ],
    meson_version: '>= 0.49.0')

gnome = import('gnome')

libfprint_conf = configuration_data()
libfprint_conf.set_quoted('LIBFPRINT_VERSION', meson.project_version())

cc = meson.get_compiler('c')
cpp = meson.get_compiler('cpp')
host_system = host_machine.system()
glib_min_version = '2.56'

glib_version_def = 'GLIB_VERSION_@0@_@1@'.format(
    glib_min_version.split('.')[0], glib_min_version.split('.')[1])
common_cflags = cc.get_supported_arguments([
    '-Wall',
    '-Wcast-align',
    '-Wformat-nonliteral',
    '-Wformat-security',
    '-Wformat=2',
    '-Wignored-qualifiers',
    '-Wlogical-op',
    '-Wmissing-declarations',
    '-Wmissing-format-attribute',
    '-Wmissing-include-dirs',
    '-Wmissing-noreturn',
    '-Wpointer-arith',
    '-Wshadow',
    '-Wswitch-enum',
    '-Wtype-limits',
    '-Wundef',
    '-Wunused',
    '-Werror=address',
    '-Werror=array-bounds',
    '-Werror=empty-body',
    '-Werror=init-self',
    '-Werror=int-to-pointer-cast',
    '-Werror=main',
    '-Werror=missing-braces',
    '-Werror=nonnull',
    '-Werror=redundant-decls',
    '-Werror=return-type',
    '-Werror=sequence-point',
    '-Werror=trigraphs',
    '-Werror=write-strings',
    '-fno-strict-aliasing',
    '-DGLIB_VERSION_MIN_REQUIRED=' + glib_version_def,
    '-DGLIB_VERSION_MAX_ALLOWED=' + glib_version_def,
    '-D_GNU_SOURCE',
    '-DG_LOG_DOMAIN="@0@"'.format(meson.project_name()),
])
c_cflags = cc.get_supported_arguments([
    '-Wimplicit-function-declaration',
    '-Wmissing-prototypes',
    '-Wnested-externs',
    '-Wold-style-definition',
    '-Wstrict-prototypes',
    '-Werror=implicit',
    '-Werror=pointer-to-int-cast',
])
add_project_arguments(common_cflags + c_cflags, language: 'c')
add_project_arguments(common_cflags, language: 'cpp')

# maintaining compatibility with the previous libtool versioning
# current = binary - interface
# revision = interface
soversion = 2
current = 0
revision = 0
libversion = '@0@.@1@.@2@'.format(soversion, current, revision)
versioned_libname = meson.project_name() + '-' + soversion.to_string()

# Dependencies
glib_dep = dependency('glib-2.0', version: '>=' + glib_min_version)
gio_dep = dependency('gio-unix-2.0', version: '>=' + glib_min_version)
gobject_dep = dependency('gobject-2.0', version: '>=' + glib_min_version)
gusb_dep = dependency('gusb', version: '>= 0.2.0')
mathlib_dep = cc.find_library('m', required: false)

# The following dependencies are only used for tests
cairo_dep = dependency('cairo', required: false)

# introspection scanning and Gio-2.0.gir
gobject_introspection = dependency('gobject-introspection-1.0', required: get_option('introspection'))

# Drivers
drivers = get_option('drivers').split(',')
virtual_drivers = [
    'virtual_image',
    'virtual_device',
    'virtual_device_storage',
]

default_drivers = [
    'upektc_img',
    'vfs5011',
    'vfs7552',
    'aes3500',
    'aes4000',
    'aes1610',
    'aes1660',
    'aes2660',
    'aes2501',
    'aes2550',
    'vfs101',
    'vfs301',
    'vfs0050',
    'etes603',
    'egis0570',
    'vcom5s',
    'synaptics',
    'elan',
    'elanmoc',
    'uru4000',
    'upektc',
    'upeksonly',
    'upekts',
    'goodixmoc',
    'goodix55a2',
    'goodix533c',
    'nb1010',
    'fpcmoc',

    # SPI
    'elanspi',
]

# FIXME: All the drivers should be fixed by adjusting the byte order.
# See https://gitlab.freedesktop.org/libfprint/libfprint/-/issues/236
endian_independent_drivers = virtual_drivers + [
    'aes3500',
    'synaptics',
]

# Opt-in only: pulls in OpenCV (SIGFM) and the socketpair TLS server.
# Not in default_drivers.
all_drivers_only = [
    'goodix533c',
]

all_drivers = default_drivers + virtual_drivers + all_drivers_only

if drivers == [ 'all' ]
    drivers = all_drivers
endif

if drivers == [ 'default' ]
    drivers = default_drivers
endif

driver_helper_mapping = {
    'aes1610' : [ 'aeslib' ],
    'aes1660' : [ 'aeslib', 'aesx660' ],
    'aes2501' : [ 'aeslib' ],
    'aes2550' : [ 'aeslib' ],
    'aes2660' : [ 'aeslib', 'aesx660' ],
    'aes3500' : [ 'aeslib', 'aes3k' ],
    'aes4000' : [ 'aeslib', 'aes3k' ],
    'uru4000' : [ 'nss' ],
    'elanspi' : [ 'udev' ],
    'goodix55a2' : [ 'openssl' ],
    'goodix55x4' : [ 'openssl' ],
    'goodix511' : [ 'openssl' ],
    'goodix5125' : [ 'openssl' ],
    'goodix53xd' : [ 'openssl' ],
    'goodix5f10' : [ 'openssl' ],
    'goodix5503' : [ 'openssl' ],
    'goodix581a' : [ 'openssl' ],
    'goodix53x5' : [ 'openssl' ],
    'goodix5e0a' : [ 'openssl' ],
    'gxfp5130' : [ 'openssl', 'udev' ],
    'gdix51c0' : [ 'openssl', 'udev' ],
    'goodix533c' : [ 'openssl', 'sigfm' ],
    'virtual_image'          : [ 'virtual' ],
    'virtual_device'         : [ 'virtual' ],
    'virtual_device_storage' : [ 'virtual' ],
}

driver_helpers = []
foreach driver : drivers
    if driver in driver_helper_mapping
        foreach helper : driver_helper_mapping[driver]
            if helper not in driver_helpers
                driver_helpers += helper
            endif
        endforeach
    endif
endforeach

# Global SIGFM opt-in: build the OpenCV backend (and define HAVE_SIGFM for
# the base) when -Dsigfm=enabled, or when a driver that requires it
# (goodix533c) is in the driver set via driver_helper_mapping.
if get_option('sigfm').enabled() and 'sigfm' not in driver_helpers
    driver_helpers += 'sigfm'
endif

# Shared ChicagoHS matcher (goodix5125 opt-in). SIGFM still wins when
# -Dsigfm=enabled; the flag only takes effect when SIGFM is off.
if 'goodix5125' in drivers and get_option('goodix5125-matcher') == 'chicago' \
        and not get_option('sigfm').enabled()
    libfprint_conf.set10('HAVE_GOODIX_CHICAGO', true)
endif

# Goodix 55a2 matcher selection. Default: nbis.
if 'goodix55a2' in drivers
    _m55a2 = get_option('goodix55a2-matcher')
    if _m55a2 == 'enclave'
        libfprint_conf.set10('HAVE_GOODIX_ENCLAVE', true)
    elif _m55a2 == 'touch'
        libfprint_conf.set10('HAVE_GOODIX_TOUCH', true)
        libfprint_conf.set10('GOODIX55A2_USE_TOUCH', true)
    elif _m55a2 == 'chicago' and not get_option('sigfm').enabled()
        libfprint_conf.set10('HAVE_GOODIX_CHICAGO', true)
    endif
endif

# Goodix 55x4 matcher selection. Default: nbis (swipe).
if 'goodix55x4' in drivers and get_option('goodix55x4-matcher') == 'touch'
    libfprint_conf.set10('HAVE_GOODIX_TOUCH', true)
    libfprint_conf.set10('GOODIX55X4_USE_TOUCH', true)
endif

# Unified goodix-touch opt-in list for the remaining Goodix TLS drivers
# (e.g. -Dgoodix-touch-drivers=goodix5f10,goodix511,goodix581a or =all).
_gt_drivers = get_option('goodix-touch-drivers')
_gt_map = {
    'goodix55a2': 'GOODIX55A2_USE_TOUCH',
    'goodix55x4': 'GOODIX55X4_USE_TOUCH',
    'goodix5f10': 'GOODIX5F10_USE_TOUCH',
    'goodix511':  'GOODIX511_USE_TOUCH',
    'goodix5125': 'GOODIX5125_USE_TOUCH',
    'goodix581a': 'GOODIX581A_USE_TOUCH',
    'goodix5503': 'GOODIX5503_USE_TOUCH',
    'goodix53xd': 'GOODIX53XD_USE_TOUCH',
    'goodix5e0a': 'GOODIX5E0A_USE_TOUCH',
    'goodix53x5': 'GOODIX53X5_USE_TOUCH',
    'gxfp5130':   'GXFP5130_USE_TOUCH',
}
_gt_all = 'all' in _gt_drivers
foreach _gdrv, _gdef : _gt_map
    if _gdrv in drivers and (_gt_all or _gdrv in _gt_drivers)
        if _gdrv == 'goodix55a2' and get_option('goodix55a2-matcher') != 'nbis'
            continue
        endif
        if _gdrv == 'goodix55x4' and get_option('goodix55x4-matcher') != 'nbis'
            continue
        endif
        libfprint_conf.set10('HAVE_GOODIX_TOUCH', true)
        libfprint_conf.set10(_gdef, true)
    endif
endforeach


if drivers.length() == 0 or drivers[0] == ''
    error('Cannot build libfprint without drivers, please specify a valid value for the drivers option')
endif

if drivers == all_drivers or drivers == default_drivers
    default_drivers_are_enabled = true
else
    default_drivers_are_enabled = true
    foreach driver: default_drivers
        if driver not in drivers
            default_drivers_are_enabled = false
            break
        endif
    endforeach
endif

udev_rules = get_option('udev_rules')
install_udev_rules = udev_rules.enabled()

optional_deps = []
have_sigfm = false

# Resolve extra dependencies
foreach i : driver_helpers
    foreach d, helpers : driver_helper_mapping
        if i in helpers
            driver = d
            break
        endif
    endforeach

    if i == 'aes3k'
        imaging_dep = dependency('pixman-1', required: false)
        if not imaging_dep.found()
            error('pixman is required for @0@ and possibly others'.format(driver))
        endif

        libfprint_conf.set10('HAVE_PIXMAN', true)
        optional_deps += imaging_dep
    elif i == 'nss'
        nss_dep = dependency('nss', required: false)
        if not nss_dep.found()
            error('nss is required for @0@ and possibly others'.format(driver))
        endif

        optional_deps += nss_dep
    elif i == 'openssl'
        openssl_dep = dependency('openssl', version: '>= 3.0', required: false)
        if not openssl_dep.found()
            error('OpenSSL is required for @0@'.format(driver))
        endif
        optional_deps += openssl_dep
        threads_dep = dependency('threads', required: false)
        if not threads_dep.found()
            error('threads is required for @0@'.format(driver))
        endif
        optional_deps += threads_dep
    elif i == 'sigfm'
        have_sigfm = true
        libfprint_conf.set10('HAVE_SIGFM', true)
        opencv_pc = dependency('opencv5', required: false)
        if not opencv_pc.found()
            opencv_pc = dependency('opencv4', required: false)
        endif
        if not opencv_pc.found()
            error('opencv (opencv5 or opencv4) is required for @0@'.format(driver))
        endif
        opencv_includes = opencv_pc.partial_dependency(compile_args: true, includes: true)
        opencv_core = cpp.find_library('opencv_core')
        opencv_features2d = cpp.find_library('opencv_features2d', required: false)
        if not opencv_features2d.found()
            opencv_features2d = cpp.find_library('opencv_features')
        endif
        opencv_flann = cpp.find_library('opencv_flann')
        opencv_imgproc = cpp.find_library('opencv_imgproc')
        opencv_dep = declare_dependency(
            dependencies: [opencv_includes, opencv_core, opencv_features2d, opencv_flann, opencv_imgproc],
        )
        optional_deps += opencv_dep
        libsigfm = static_library('sigfm',
            'sigfm/sigfm.cpp',
            dependencies: [opencv_dep],
            cpp_args: ['-std=c++17'],
            install: false)
    elif i == 'udev'
        install_udev_rules = true

        gudev_dep = dependency('gudev-1.0', required: false)
        if not gudev_dep.found()
            error('udev is required for SPI support')
        endif

        libfprint_conf.set10('HAVE_UDEV', true)

        optional_deps += gudev_dep
    endif
endforeach

if udev_rules.disabled()
    install_udev_rules = false
endif

if install_udev_rules
    udev_rules_dir = get_option('udev_rules_dir')
    if udev_rules_dir == 'auto'
        udev_dep = dependency('udev')
        udev_rules_dir = udev_dep.get_pkgconfig_variable('udevdir') + '/rules.d'
    endif
endif

supported_drivers = []
foreach driver: drivers
    if build_machine.endian() == 'little' or driver in endian_independent_drivers
        supported_drivers += driver
    else
        warning('Driver @0@ is not supported by big endian cpu @1@. Please, fix it!'.format(
            driver, build_machine.cpu()))
    endif
endforeach

if default_drivers_are_enabled and supported_drivers != drivers
    default_drivers_are_enabled = false
endif

root_inc = include_directories('.')

udev_hwdb = get_option('udev_hwdb')
if not udev_hwdb.disabled()
    # systemd v248 includes our autosuspend rules
    udev_versioned_dep = dependency('udev', version: '>= 248', required: false)
    udev_hwdb_dir = get_option('udev_hwdb_dir')
    if udev_hwdb.auto()
        if udev_versioned_dep.found()
            udev_hwdb_dir = ''
        endif
    else
        if udev_versioned_dep.found()
            warning('udev hwdb will be installed by both systemd and libfprint')
        endif
    endif

    if udev_hwdb_dir == 'auto'
        udev_dep = dependency('udev')
        udev_hwdb_dir = udev_dep.get_pkgconfig_variable('udevdir') + '/hwdb.d'
    endif
else
    udev_hwdb_dir = ''
endif

if get_option('gtk-examples')
    gnome = import('gnome')

    gtk_dep = dependency('gtk+-3.0', required: false)
    if not gtk_dep.found()
        error('GTK+ 3.x is required for GTK+ examples')
    endif
endif

# Some dependency resolving happens inside here
subdir('libfprint')

configure_file(output: 'config.h', configuration: libfprint_conf)

subdir('examples')
if get_option('doc')
    gnome = import('gnome')
    subdir('doc')
endif
if get_option('gtk-examples')
    subdir('demo')
endif

subdir('data')
subdir('tests')

pkgconfig = import('pkgconfig')
pkgconfig.generate(
    name: versioned_libname,
    description: 'Generic C API for fingerprint reader access',
    version: meson.project_version(),
    libraries: libfprint,
    requires: [gio_dep, gobject_dep],
    subdirs: versioned_libname,
    filebase: versioned_libname,
)

summary({'Drivers': drivers, }, section: 'Drivers')

# Goodix GF3206 (27c6:55a2) PSK provisioning/recovery helpers. The
# sensor-facing check/reset is a compiled libusb tool; the Python scripts
# handle offline Windows-DPAPI/registry recovery.
if 'goodix55a2' in drivers
    goodix55a2_psk_tool_dep = dependency('libusb-1.0', required: false)
    if goodix55a2_psk_tool_dep.found()
        executable('goodix55a2-psk-tool',
            'libfprint/drivers/goodix55a2-psk-tool.c',
            dependencies: goodix55a2_psk_tool_dep,
            install: true)
    endif

    # Meson preserves the source directory name, so the parent is datadir/.
    install_subdir('tools/goodix55a2',
        install_dir: get_option('datadir'),
        exclude_directories: ['__pycache__'])
endif
