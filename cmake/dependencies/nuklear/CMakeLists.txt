CPMAddPackage(
	NAME PublisherNuklear
	VERSION 4.13.4
	URL https://codeload.github.com/Immediate-Mode-UI/Nuklear/tar.gz/f101764f7a2ec99e0db7895d148069eda96cce2b
	URL_HASH SHA256=b3c582613d2aebef0063f69a4c2344f7312bb51bc501de8a0ee661d54f06f662
	DOWNLOAD_ONLY YES
)
add_library(publisher_nuklear INTERFACE)
target_include_directories(publisher_nuklear SYSTEM INTERFACE
	"${PublisherNuklear_SOURCE_DIR}")
target_compile_definitions(publisher_nuklear INTERFACE
	NK_INCLUDE_FIXED_TYPES NK_INCLUDE_STANDARD_IO
	NK_INCLUDE_STANDARD_VARARGS NK_INCLUDE_DEFAULT_ALLOCATOR
	NK_INCLUDE_VERTEX_BUFFER_OUTPUT NK_INCLUDE_FONT_BAKING NK_INPUT_MAX=4096)
file(READ "${PublisherNuklear_SOURCE_DIR}/LICENSE" nuklear_license)
file(READ "${publisher_gui_sdl_source_dir}/LICENSE.txt" sdl_license)
file(READ "${publisher_gui_sdl_source_dir}/src/video/yuv2rgb/LICENSE"
	yuv2rgb_license)
file(WRITE "${publisher_gui_notices}"
	"Nuklear\n${nuklear_license}\nSDL\n${sdl_license}\n"
	"SDL YUV conversion (yuv2rgb)\n${yuv2rgb_license}\n")
