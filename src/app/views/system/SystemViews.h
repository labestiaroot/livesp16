// The System area's parts in app/views/system/ (registered by app/views/SystemArea.cpp).
#pragma once

namespace app
{
class UiRouter;
struct AppContext;

// UTILITY › CONTROLLERS and KEYBOARD MAP (Controllers.cpp): the views "utility.controllers" / "utility.keyboardMap",
// the controllers.* and keyboard.* commands.
void registerControllerPages(UiRouter&, AppContext&);
// UTILITY's CONTROLLERS row: connected controllers, −1 = no controller layer.
int controllerCount(const AppContext&);
} // namespace app
