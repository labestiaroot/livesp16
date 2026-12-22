# Host tools built with the program (plan §3.3 tools/).
add_executable(sixteen-dump sixteen-dump/main.cpp)
target_link_libraries(sixteen-dump PRIVATE app::services)
app_target_defaults(sixteen-dump)
app_deliverable(sixteen-dump)

# Generate a native project for the USB boot smoke test.
add_executable(usb-smoke-project usb-smoke-project.cpp)
target_link_libraries(usb-smoke-project PRIVATE app::services)
app_target_defaults(usb-smoke-project)

# Documentation media (scripts/capture-docs-media.sh): the demo project generator and the offscreen capture driver.
add_executable(sp16live-demo-project EXCLUDE_FROM_ALL demo/make-demo-project.cpp)
target_link_libraries(sp16live-demo-project PRIVATE app::services app::domain app::edit)
app_target_defaults(sp16live-demo-project)
add_executable(sp16live-media-capture EXCLUDE_FROM_ALL media/capture-media.cpp)
target_link_libraries(sp16live-media-capture PRIVATE app::app)
app_target_defaults(sp16live-media-capture)
add_executable(sp16live-ui-sheet EXCLUDE_FROM_ALL media/ui-sheets.cpp)
target_link_libraries(sp16live-ui-sheet PRIVATE app::gui)
app_target_defaults(sp16live-ui-sheet)
