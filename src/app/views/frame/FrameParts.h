// The Frame area's larger parts (app/views/FrameArea.cpp registers them): PROJECT / OPEN / DELETE (the ProjectSource
// over app::Document) and RENDER AUDIO (the RenderHost over domain::render and the render.* preferences).
#pragma once

namespace app
{
class UiRouter;
struct AppContext;

namespace frame
{
void registerProjectViews(UiRouter&, AppContext&);
void registerRenderViews(UiRouter&, AppContext&);
} // namespace frame
} // namespace app
