# Host tools built with the program (plan §3.3 tools/).
add_executable(sixteen-dump sixteen-dump/main.cpp)
target_link_libraries(sixteen-dump PRIVATE app::services)
app_target_defaults(sixteen-dump)
app_deliverable(sixteen-dump)

# Generate a native project for the USB boot smoke test.
add_executable(usb-smoke-project EXCLUDE_FROM_ALL usb-smoke-project.cpp)
target_link_libraries(usb-smoke-project PRIVATE app::services)
app_target_defaults(usb-smoke-project)
