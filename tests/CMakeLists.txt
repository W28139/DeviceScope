# 协议单元测试：基于 Qt Test，目前只校验协议常量
add_executable(devicescope_proto_tests
    test_placeholder.cpp
)

# 链接 Qt Test 框架和被测试的协议库
target_link_libraries(devicescope_proto_tests
    PRIVATE
        Qt6::Test
        devicescope_proto
)

# 应用项目统一的编译警告选项
devicescope_set_warnings(devicescope_proto_tests)

# 注册到 CTest：可用 ctest --preset linux-debug 运行
add_test(NAME proto_placeholder COMMAND devicescope_proto_tests)

# 编解码测试：CRC、报文头、各消息体往返、边界值
add_executable(devicescope_codec_tests
    test_codec.cpp
)

target_link_libraries(devicescope_codec_tests
    PRIVATE
        Qt6::Test
        devicescope_proto
)

devicescope_set_warnings(devicescope_codec_tests)

add_test(NAME proto_codec COMMAND devicescope_codec_tests)

# 流式解包测试：半包、粘包、坏包重同步与上限
add_executable(devicescope_stream_tests
    test_stream.cpp
)

target_link_libraries(devicescope_stream_tests
    PRIVATE
        Qt6::Test
        devicescope_proto
)

devicescope_set_warnings(devicescope_stream_tests)

add_test(NAME proto_stream COMMAND devicescope_stream_tests)

# 模拟器测试：握手、心跳、命令、遥测速率、报警滞回
add_executable(devicescope_simulator_tests
    test_simulator.cpp
)

target_link_libraries(devicescope_simulator_tests
    PRIVATE
        Qt6::Test
        devicescope_simulator_core
)

devicescope_set_warnings(devicescope_simulator_tests)

add_test(NAME simulator COMMAND devicescope_simulator_tests)

# 客户端网络测试：连接/握手/断开循环与失败提示
add_executable(devicescope_client_tests
    test_client_network.cpp
)

target_link_libraries(devicescope_client_tests
    PRIVATE
        Qt6::Test
        devicescope_client_core
        devicescope_simulator_core
)

devicescope_set_warnings(devicescope_client_tests)

add_test(NAME client_network COMMAND devicescope_client_tests)

# 遥测有界队列测试：FIFO、满时丢最旧、批量取出与并发写入
add_executable(devicescope_telemetry_tests
    test_telemetry_queue.cpp
)

target_link_libraries(devicescope_telemetry_tests
    PRIVATE
        Qt6::Test
        devicescope_client_core
)

devicescope_set_warnings(devicescope_telemetry_tests)

add_test(NAME telemetry_queue COMMAND devicescope_telemetry_tests)

# 存储测试：建表、索引、schema_version 与重复启动
add_executable(devicescope_storage_tests
    test_storage.cpp
)

target_link_libraries(devicescope_storage_tests
    PRIVATE
        Qt6::Test
        devicescope_storage
)

devicescope_set_warnings(devicescope_storage_tests)

add_test(NAME storage COMMAND devicescope_storage_tests)

# 历史查询测试：分页顺序、时间范围、单页上限与 CSV 输出
add_executable(devicescope_history_tests
    test_history.cpp
)

target_link_libraries(devicescope_history_tests
    PRIVATE
        Qt6::Test
        devicescope_storage
)

devicescope_set_warnings(devicescope_history_tests)

add_test(NAME history COMMAND devicescope_history_tests)

# 日志测试：文件滚动、分类行写入、级别过滤与多线程写入
add_executable(devicescope_logging_tests
    test_logging.cpp
)

target_link_libraries(devicescope_logging_tests
    PRIVATE
        Qt6::Test
        devicescope_client_core
)

devicescope_set_warnings(devicescope_logging_tests)

add_test(NAME logging COMMAND devicescope_logging_tests)

# 故障集成测试：QProcess 启动真实模拟器，覆盖正常链路与故障注入场景
add_executable(devicescope_integration_tests
    test_fault_integration.cpp
)

target_link_libraries(devicescope_integration_tests
    PRIVATE
        Qt6::Test
        devicescope_client_core
        devicescope_storage
)

# 模拟器可执行文件路径在编译期注入，测试运行时直接启动它
target_compile_definitions(devicescope_integration_tests
    PRIVATE
        DEVICESCOPE_SIMULATOR_PATH="$<TARGET_FILE:devicescope_simulator>"
)

add_dependencies(devicescope_integration_tests devicescope_simulator)

devicescope_set_warnings(devicescope_integration_tests)

add_test(NAME integration COMMAND devicescope_integration_tests)
set_tests_properties(integration PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

# 稳定性测试程序：默认运行 5 分钟并输出 CSV；这里只跑 5 秒冒烟
add_executable(devicescope_stability
    stability_main.cpp
)

target_link_libraries(devicescope_stability
    PRIVATE
        devicescope_client_core
        devicescope_storage
        devicescope_simulator_core
)

devicescope_set_warnings(devicescope_stability)

set_target_properties(devicescope_stability PROPERTIES
    OUTPUT_NAME devicescope-stability
)

add_test(NAME stability_smoke
    COMMAND $<TARGET_FILE:devicescope_stability> --seconds 5 --rate 100
            --csv ${CMAKE_BINARY_DIR}/stability-smoke.csv
)
set_tests_properties(stability_smoke PROPERTIES
    TIMEOUT 60
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS stability
)
