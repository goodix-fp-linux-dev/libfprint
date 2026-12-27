
sigfm_sources = ['sigfm.cpp']

# Accept either OpenCV 4 (the original target) or OpenCV 5.
opencv = dependency('opencv4', required: false, version: '>=4.5.0')
if not opencv.found()
    opencv = dependency('opencv5', required: true, version: '>=5.0.0')
endif

libsigfm = static_library('sigfm',
        sigfm_sources,
        dependencies: [opencv],
)

# The upstream doctest-based unit tests are optional and only built when
# doctest is available.
doctest = dependency('doctest', required: false, version: ['>=2.0.0', '<3.0.0'])
if doctest.found()
    sigfm_tests = executable('sigfm-tests', ['./tests.cpp'], dependencies: [doctest, opencv], link_with: [libsigfm])
endif
