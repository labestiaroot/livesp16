# viewmodel/: pure UI projection structs shared between app and gui (no gui/app dependencies).
app_module(viewmodel SOURCES Views.cpp DEPS app::base app::model app::params app::domain)
