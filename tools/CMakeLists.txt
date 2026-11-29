# Host tools built with the program (plan §3.3 tools/).
add_executable(sixteen-dump sixteen-dump/main.cpp)
target_link_libraries(sixteen-dump PRIVATE app::services)
app_target_defaults(sixteen-dump)
app_deliverable(sixteen-dump)
