gtest_dep = dependency('gtest', main: true, disabler: true, required: false)
gmock_dep = dependency('gmock', disabler: true, required: false)
if not gtest_dep.found() or not gmock_dep.found()
    gtest_proj = import('cmake').subproject('googletest', required: false)
    if gtest_proj.found()
        gtest_dep = declare_dependency(
            dependencies: [
                dependency('threads'),
                gtest_proj.dependency('gtest'),
                gtest_proj.dependency('gtest_main'),
            ],
        )
        gmock_dep = gtest_proj.dependency('gmock')
    else
        assert(
            not get_option('tests').allowed(),
            'Googletest is required if tests are enabled',
        )
    endif
endif

ut_deps_list = [gtest_dep]

ut_deps_list += default_deps
src_inc = include_directories('..')

test(
    'test_utils',
    executable(
        'test_utils',
        'test_Utils.cpp',
        '../Utils.cpp',
        dependencies: ut_deps_list,
        implicit_include_directories: false,
        include_directories: src_inc,
    ),
)

test(
    'test_ipmb',
    executable(
        'test_ipmb',
        '../ipmb/IpmbSensor.cpp',
        '../Utils.cpp',
        '../ipmb/IpmbSDRSensor.cpp',
        'test_IpmbSensor.cpp',
        dependencies: ut_deps_list,
        link_with: [utils_a, thresholds_a, devicemgmt_a],
        implicit_include_directories: false,
        include_directories: src_inc,
    ),
)

test(
    'test_openocd_port_forward_ports',
    executable(
        'test_openocd_port_forward_ports',
        '../OpenOCDPortForwardPorts.cpp',
        'test_OpenOCDPortForwardPorts.cpp',
        dependencies: ut_deps_list,
        implicit_include_directories: false,
        include_directories: src_inc,
    ),
)

test(
    'test_write_protect_reactive_graph',
    executable(
        'test_write_protect_reactive_graph',
        '../nvidia-fw-write-protect/ReactiveGraph.cpp',
        'test_WriteProtectReactiveGraph.cpp',
        dependencies: [gtest_dep],
        implicit_include_directories: false,
        include_directories: '../nvidia-fw-write-protect',
    ),
)

# The stubs directory comes first on the include path so that its gpiod.hpp
# and AsyncSet.hpp replace libgpiod and the com.nvidia.Async D-Bus bindings.
test(
    'test_write_protect_gpio',
    executable(
        'test_write_protect_gpio',
        '../nvidia-fw-write-protect/Protectors/Gpio.cpp',
        'test_WriteProtectGpio.cpp',
        dependencies: [ut_deps_list, dependency('libsystemd')],
        implicit_include_directories: false,
        include_directories: [
            'write-protect-stubs',
            '../nvidia-fw-write-protect',
        ],
    ),
    timeout: 60,
)
