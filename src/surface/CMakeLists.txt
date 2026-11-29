# surface/: the physical user interface (plan §12.3): the input router, pad modes, key chords, the step / SCENE /
# PATTERN keys, encoder acceleration and the lamp rules. Includes base, hal and domain only (check-deps).
app_module(surface SOURCES Encoders.cpp InputRouter.cpp KeyChords.cpp LampModel.cpp LampRules.cpp PadModes.cpp
                           StepKeys.cpp
           DEPS app::base app::hal app::domain)
