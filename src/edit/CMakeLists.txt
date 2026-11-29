# edit/: commands, the typed change set, undo (plan §4.3). Includes base, model and params.
app_module(edit SOURCES ChangeSet.cpp Commands.cpp UndoStack.cpp CommandBus.cpp DEPS app::base app::model app::params)
