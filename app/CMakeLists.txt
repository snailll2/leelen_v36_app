# cmake 最低版本号要求
cmake_minimum_required(VERSION 2.8)
# 项目名称
project(ak37e_lvgl8 LANGUAGES C)
# 选择要使用的编译器，请确保系统环境变量包含编译器路径
set(CMAKE_C_COMPILER "arm-anykav500-linux-uclibcgnueabi-gcc")
# 设置编译选项
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu99")
# 2026-09-19:APP 分区 5MB 顶破(加了监控:RTSP 客户端 + 硬件解码)。
# 按函数/数据分节 + 链接期回收未引用段,把 LVGL 里没用到的部件丢掉(不改优化级别、不动运行时行为)。
add_compile_options(-ffunction-sections -fdata-sections)
# 2026-09-19 诊断:拦 app 侧 free(),抓"用 libc free 释放 LVGL 池/BSS 指针"的调用者
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--wrap=free -Wl,--gc-sections")
# 打开 Anyka 平台实现(B 全套音视频后端:camera/rsip/audio 走真实 vi/venc/ai/ao)
add_compile_options(-DIC_PLATFORM_AK)
# 添加头文件目录(ak 媒体头 + 模板内部头)
include_directories(
  "${CMAKE_CURRENT_SOURCE_DIR}/ak37e/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/intercom"
)
# 添加需要链接的库文件目录
link_directories("${CMAKE_CURRENT_SOURCE_DIR}/ak37e/lib")
# 查找目录下的所有源文件，并将名称保存到 *_SRCS 变量
aux_source_directory(. MAIN_SRCS)
file(GLOB_RECURSE AK37E_SRCS ak37e/*.c)
file(GLOB_RECURSE LVGL_SRCS lvgl/*.c)
file(GLOB_RECURSE INTERCOM_SRCS intercom/*.c)
# 指定生成目标，链接库
add_executable(leelen_intercom ${LVGL_SRCS} ${AK37E_SRCS} ${INTERCOM_SRCS} ${MAIN_SRCS})
target_link_libraries(
leelen_intercom
-Wl,--start-group
libplat_ao.a libplat_ai.a libplat_vqe.a libakaudiofilter.a libplat_common.a libplat_log.a libplat_dbg.a
libplat_mem.a libpthread.a libplat_thread.a libplat_vo.a libplat_tde.a libplat_osal.a
libplat_vi.a libmpi_venc.a libakv_encode.a libmpi_aenc.a libakaudiocodec.a libmpi_vdec.a libakv_decode.a
-Wl,--end-group
)
