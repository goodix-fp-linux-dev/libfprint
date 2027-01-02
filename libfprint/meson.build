libfprint_sources = [
    'fp-context.c',
    'fp-device.c',
    'fp-image.c',
    'fp-print.c',
    'fp-image-device.c',
]

libfprint_private_sources = [
    'fpi-assembling.c',
    'fpi-byte-reader.c',
    'fpi-byte-writer.c',
    'fpi-device.c',
    'fpi-image-device.c',
    'fpi-image.c',
    'fpi-print.c',
    'fpi-ssm.c',
    'fpi-usb-transfer.c',
    'fpi-spi-transfer.c',
    # Shared ChicagoHS matcher base (vendored from berkekbgz/libfprint-goodix-spi
    # lib/goodix/chicago, chip 0x2504). Compiled always; the driver/print
    # integration is gated by HAVE_GOODIX_CHICAGO. UNVALIDATED on hardware.
    'drivers/goodix-chicago/goodix-chicago.c',
    'drivers/goodix-chicago/goodix-chicago-bir.c',
    'drivers/goodix-chicago/goodix-chicago-calibration.c',
    'drivers/goodix-chicago/goodix-chicago-enrollment.c',
    'drivers/goodix-chicago/goodix-chicago-feature.c',
    'drivers/goodix-chicago/goodix-chicago-late-rejection-compat.c',
    'drivers/goodix-chicago/goodix-chicago-late-rejection.c',
    'drivers/goodix-chicago/goodix-chicago-match.c',
    'drivers/goodix-chicago/goodix-chicago-preprocess.c',
    'drivers/goodix-chicago/goodix-chicago-runtime.c',
    'drivers/goodix-chicago/goodix-chicago-template.c',
    'drivers/goodix-chicago/goodix-crc.c',
    # Goodix 55a2-family enclave matcher (UNVALIDATED clean-room RE).
    # Compiled always; driver/print integration gated by HAVE_GOODIX_ENCLAVE.
    'drivers/goodix-enclave/goodix-enclave.c',
    # Unified Goodix touch matcher (geometry-agnostic, OpenCV-free).
    # Compiled always; driver/print integration gated by HAVE_GOODIX_TOUCH.
    'drivers/goodix-touch/goodix-touch-profile.c',
    'drivers/goodix-touch/goodix-touch-prep.c',
    'drivers/goodix-touch/goodix-touch-feat.c',
    'drivers/goodix-touch/goodix-touch-match.c',
    'drivers/goodix-touch/goodix-touch-tpl.c',
]

libfprint_public_headers = [
    'fp-context.h',
    'fp-device.h',
    'fp-image-device.h',
    'fp-image.h',
    'fp-print.h',
]

libfprint_private_headers = [
    'fpi-assembling.h',
    'fpi-byte-reader.h',
    'fpi-byte-utils.h',
    'fpi-byte-writer.h',
    'fpi-compat.h',
    'fpi-context.h',
    'fpi-device.h',
    'fpi-image-device.h',
    'fpi-image.h',
    'fpi-log.h',
    'fpi-minutiae.h',
    'fpi-print.h',
    'fpi-usb-transfer.h',
    'fpi-spi-transfer.h',
    'fpi-ssm.h',
]

nbis_sources = [
    'nbis/bozorth3/bozorth3.c',
    'nbis/bozorth3/bz_alloc.c',
    'nbis/bozorth3/bz_drvrs.c',
    'nbis/bozorth3/bz_gbls.c',
    'nbis/bozorth3/bz_io.c',
    'nbis/bozorth3/bz_sort.c',
    'nbis/mindtct/binar.c',
    'nbis/mindtct/block.c',
    'nbis/mindtct/chaincod.c',
    'nbis/mindtct/contour.c',
    'nbis/mindtct/detect.c',
    'nbis/mindtct/dft.c',
    'nbis/mindtct/free.c',
    'nbis/mindtct/getmin.c',
    'nbis/mindtct/globals.c',
    'nbis/mindtct/imgutil.c',
    'nbis/mindtct/init.c',
    'nbis/mindtct/line.c',
    'nbis/mindtct/link.c',
    'nbis/mindtct/log.c',
    'nbis/mindtct/loop.c',
    'nbis/mindtct/maps.c',
    'nbis/mindtct/matchpat.c',
    'nbis/mindtct/minutia.c',
    'nbis/mindtct/morph.c',
    'nbis/mindtct/quality.c',
    'nbis/mindtct/remove.c',
    'nbis/mindtct/ridges.c',
    'nbis/mindtct/shape.c',
    'nbis/mindtct/sort.c',
    'nbis/mindtct/util.c',
    'nbis/mindtct/xytreps.c',
]

driver_sources = {
    'upekts' :
        [ 'drivers/upekts.c', 'drivers/upek_proto.c' ],
    'upektc' :
        [ 'drivers/upektc.c' ],
    'upeksonly' :
        [ 'drivers/upeksonly.c' ],
    'uru4000' :
        [ 'drivers/uru4000.c' ],
    'aes1610' :
        [ 'drivers/aes1610.c' ],
    'aes1660' :
        [ 'drivers/aes1660.c' ],
    'aes2501' :
        [ 'drivers/aes2501.c' ],
    'aes2550' :
        [ 'drivers/aes2550.c' ],
    'aes2660' :
        [ 'drivers/aes2660.c' ],
    'aes3500' :
        [ 'drivers/aes3500.c' ],
    'aes4000' :
        [ 'drivers/aes4000.c' ],
    'vcom5s' :
        [ 'drivers/vcom5s.c' ],
    'vfs101' :
        [ 'drivers/vfs101.c' ],
    'vfs301' :
        [ 'drivers/vfs301.c', 'drivers/vfs301_proto.c' ],
    'vfs5011' :
        [ 'drivers/vfs5011.c' ],
    'vfs7552' :
        [ 'drivers/vfs7552.c' ],
    'upektc_img' :
        [ 'drivers/upektc_img.c',  'drivers/upek_proto.c' ],
    'etes603' :
        [ 'drivers/etes603.c' ],
    'egis0570' :
        [ 'drivers/egis0570.c' ],
    'vfs0050' :
        [ 'drivers/vfs0050.c' ],
    'elan' :
        [ 'drivers/elan.c' ],
    'elanmoc' :
        [ 'drivers/elanmoc/elanmoc.c' ],
    'elanspi' :
        [ 'drivers/elanspi.c' ],
    'nb1010' :
        [ 'drivers/nb1010.c' ],
    'virtual_image' :
        [ 'drivers/virtual-image.c' ],
    'virtual_device' :
        [ 'drivers/virtual-device.c' ],
    'virtual_device_storage' :
        [ 'drivers/virtual-device-storage.c' ],
    'synaptics' :
        [ 'drivers/synaptics/synaptics.c', 'drivers/synaptics/bmkt_message.c' ],
    'goodixmoc' :
        [ 'drivers/goodixmoc/goodix.c', 'drivers/goodixmoc/goodix_proto.c' ],
    'goodix55a2' :
        [ 'drivers/goodix55a2.c', 'drivers/goodix55a2-image.c',
          'drivers/goodix55a2-secrets.c', 'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c',
          'drivers/goodix-tls-nngate.c' ],
    'goodix5125' :
        [ 'drivers/goodix5125.c', 'drivers/goodix5125-profile.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c' ],
    'goodix55x4' :
        [ 'drivers/goodix55x4.c', 'drivers/goodix55x4-profile.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c' ],
    'gxfp5130' :
        [ 'drivers/gxfp5130.c', 'drivers/gxfp5130-profile.c',
          'drivers/goodix-tls-session.c' ],
    'gdix51c0' :
        [ 'drivers/gdix51c0.c', 'drivers/gdix51c0-profile.c',
          'drivers/goodix-tls-image.c', 'drivers/goodix-tls-session.c' ],
    'goodix53xd' :
        [ 'drivers/goodix53xd.c', 'drivers/goodix53xd-profile.c',
          'drivers/goodix53xd_match.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c' ],
    'goodix511' :
        [ 'drivers/goodix511.c', 'drivers/goodix511-profile.c',
          'drivers/goodix-tls-bestofn.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c' ],
    'goodix5503' :
        [ 'drivers/goodix5503.c', 'drivers/goodix5503-profile.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c' ],
    'goodix581a' :
        [ 'drivers/goodix581a.c', 'drivers/goodix581a-profile.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c' ],
    'goodix53x5' :
        [ 'drivers/goodix53x5.c', 'drivers/goodix53x5-profile.c',
          'drivers/goodix53x5_proto.c',
          'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-config.c' ],
    'goodix5f10' :
        [ 'drivers/goodix5f10.c', 'drivers/goodix5f10-profile.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c', 'drivers/goodix-tls-config.c' ],
    'goodix5e0a' :
        [ 'drivers/goodix5e0a.c', 'drivers/goodix5e0a-profile.c',
          'drivers/goodix-tls-bestofn.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-psk.c', 'drivers/goodix-tls-image.c',
          'drivers/goodix-tls-session.c' ],
    'goodix533c' :
        [ 'drivers/goodix533c/goodix533c.c',
          'drivers/goodix533c/goodix533c-profile.c',
          'drivers/goodix533c/goodix533c-match.c',
          'drivers/goodix533c/goodix533c-enroll.c',
          'drivers/goodix533c/goodix533c-auth.c',
          'drivers/goodix533c/goodixtls.c',
          'drivers/goodix-tls-proto.c',
          'drivers/goodix-tls-image.c' ],

    'fpcmoc' :
        [ 'drivers/fpcmoc/fpc.c' ],
}

helper_sources = {
    'aeslib' :
        [ 'drivers/aeslib.c' ],
    'aesx660' :
        [ 'drivers/aesx660.c' ],
    'aes3k' :
        [ 'drivers/aes3k.c' ],
    'nss' :
        [ ],
    'udev' :
        [ ],
    'virtual' :
        [ 'drivers/virtual-device-listener.c' ],
    'openssl' : [],
    'sigfm' : [],
}

drivers_sources = []
drivers_cflags = []
foreach driver: drivers
    drivers_sources += driver_sources[driver]
    if driver == 'goodix55a2' and get_option('goodix55a2-nn-gate')
        # Experimental scalar quality gate: off by default. When on,
        # goodix55a2.c calls goodix_tls_nngate_* in addition to (never
        # instead of) the scalar presence/MAD rules.
        drivers_cflags += '-DGOODIX55A2_NN_GATE=1'
    endif
endforeach
foreach helper : driver_helpers
    drivers_sources += helper_sources[helper]
endforeach


fp_enums = gnome.mkenums_simple('fp-enums',
    sources: libfprint_public_headers,
    install_header: true,
    install_dir: get_option('includedir') / versioned_libname,
)
fp_enums_h = fp_enums[1]

fpi_enums = gnome.mkenums_simple('fpi-enums',
    sources: libfprint_private_headers,
    install_header: false,
)
fpi_enums_h = fpi_enums[1]

enums_dep = declare_dependency(
    sources: [ fp_enums_h, fpi_enums_h ]
)

# Export the drivers' types to the core code
drivers_type_list = []
drivers_type_func = []
drivers_type_list += '#include <glib-object.h>'
drivers_type_list += '#include "fpi-context.h"'
drivers_type_list += ''
drivers_type_func += 'GArray *'
drivers_type_func += 'fpi_get_driver_types (void)'
drivers_type_func += '{'
drivers_type_func += '  GArray *drivers = g_array_new (TRUE, FALSE, sizeof (GType));'
drivers_type_func += '  GType t;'
drivers_type_func += ''
foreach driver: supported_drivers
    drivers_type_list += 'extern GType (fpi_device_' + driver + '_get_type) (void);'
    drivers_type_func += '  t = fpi_device_' + driver + '_get_type ();'
    drivers_type_func += '  g_array_append_val (drivers, t);'
    drivers_type_func += ''
endforeach
drivers_type_list += ''
drivers_type_func += '  return drivers;'
drivers_type_func += '}'

drivers_sources += configure_file(input: 'empty_file',
    output: 'fpi-drivers.c',
    capture: true,
    command: [
        'echo',
        '\n'.join(drivers_type_list + [] + drivers_type_func)
    ])

deps = [
    enums_dep,
    gio_dep,
    glib_dep,
    gobject_dep,
    gusb_dep,
    mathlib_dep,
] + optional_deps

# These are empty and only exist so that the include directories are created
# in the build tree. This silences a build time warning.
subdir('nbis/include')
subdir('nbis/libfprint-include')
deps += declare_dependency(include_directories: [
    root_inc,
    include_directories('nbis/include'),
    include_directories('nbis/libfprint-include'),
])

libnbis = static_library('nbis',
    nbis_sources,
    dependencies: deps,
    c_args: cc.get_supported_arguments([
        '-Wno-error=redundant-decls',
        '-Wno-redundant-decls',
        '-Wno-discarded-qualifiers',
        '-Wno-array-bounds',
        '-Wno-array-parameter',
    ]),
    install: false)

libfprint_private = static_library('fprint-private',
    sources: [
        fpi_enums,
        libfprint_private_sources,
    ],
    dependencies: deps,
    link_with: libnbis,
    install: false)

libfprint_drivers_link_with = [libfprint_private]
if have_sigfm
    libfprint_drivers_link_with += libsigfm
endif

libfprint_drivers = static_library('fprint-drivers',
    sources: drivers_sources,
    c_args: drivers_cflags,
    dependencies: deps,
    link_with: libfprint_drivers_link_with,
    install: false)

mapfile = files('libfprint.ver')
vflag = '-Wl,--version-script,@0@/@1@'.format(meson.source_root(), mapfile[0])

libfprint_link_with = [libfprint_drivers, libfprint_private]
if have_sigfm
    libfprint_link_with += libsigfm
endif

libfprint = shared_library(versioned_libname.split('lib')[1],
    sources: [
        fp_enums,
        libfprint_sources,
    ],
    soversion: soversion,
    version: libversion,
    link_args : vflag,
    link_depends : mapfile,
    link_with: libfprint_link_with,
    dependencies: deps,
    install: true)

libfprint_dep = declare_dependency(link_with: libfprint,
    include_directories: root_inc,
    dependencies: [
        enums_dep,
        gio_dep,
        glib_dep,
        gobject_dep,
        gusb_dep,
    ])

install_headers(['fprint.h'] + libfprint_public_headers,
    subdir: versioned_libname
)

libfprint_private_dep_link_with = [libfprint_private]
if have_sigfm
    libfprint_private_dep_link_with += libsigfm
endif

libfprint_private_dep = declare_dependency(
    include_directories: include_directories('.'),
    link_with: libfprint_private_dep_link_with,
    dependencies: [
        deps,
        libfprint_dep,
    ]
)

if 'goodix533c' in drivers
    goodix533c_capture_test = executable('goodix533c-capture-test',
        'drivers/goodix533c/capture_test.c',
        dependencies: libfprint_private_dep,
        link_with: libfprint_drivers,
        install: false)
endif

udev_hwdb = executable('fprint-list-udev-hwdb',
    'fprint-list-udev-hwdb.c',
    dependencies: libfprint_private_dep,
    link_with: libfprint_drivers,
    install: false)

udev_hwdb_generator = custom_target('udev-hwdb',
    output: 'autosuspend.hwdb',
    depend_files: drivers_sources,
    capture: true,
    command: [ udev_hwdb ],
    install: false,
)

if install_udev_rules
    udev_rules = executable('fprint-list-udev-rules',
        'fprint-list-udev-rules.c',
        dependencies: libfprint_private_dep,
        link_with: libfprint_drivers,
        install: false)

    custom_target('udev-rules',
        output: '70-@0@.rules'.format(versioned_libname),
        depend_files: drivers_sources,
        capture: true,
        command: [ udev_rules ],
        install: true,
        install_dir: udev_rules_dir,
    )
endif

sync_udev_udb = custom_target('sync-udev-hwdb',
    depends: udev_hwdb_generator,
    output: 'sync-udev-hwdb',
    install: false,
    command: [
        'cp', '-v',
        udev_hwdb_generator.full_path(),
        meson.source_root() / 'data'
    ]
)

alias_target('sync-udev-hwdb', sync_udev_udb)

supported_devices = executable('fprint-list-supported-devices',
    'fprint-list-supported-devices.c',
    dependencies: libfprint_private_dep,
    link_with: libfprint_drivers,
    install: false)


if get_option('introspection')
    # We do *not* include the private header here
    libfprint_girtarget = gnome.generate_gir(libfprint,
        sources : fp_enums + [
            libfprint_public_headers,
            libfprint_sources,
        ],
        nsversion : '@0@.0'.format(soversion),
        namespace : 'FPrint',
        symbol_prefix : 'fp_',
        identifier_prefix : 'Fp',
        export_packages : 'fprint',
        extra_args : [
            '--c-include=fprint.h',
        ],
        link_with : libfprint,
        dependencies : [
            gio_dep,
            gobject_dep,
            gusb_dep,
        ],
        includes : [
            'Gio-2.0',
            'GObject-2.0',
            'GUsb-1.0',
        ],
        install : true)
    libfprint_gir = libfprint_girtarget[0]
    libfprint_typelib = libfprint_girtarget[1]
endif
