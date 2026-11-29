# RENDER AUDIO: commands

No UiCommand ids. A render batch is started through the `RenderHost` interface (`RenderHost.h`) that the app hands
over in the `"render"` view (`RenderView::host`): `start(RenderRequest)` (MIX / tracks / mode / repeats /
destination / current scene and pattern; the domain builds the jobs from it and the render.* preferences), `cancel()`,
`status()` read every frame. Without it RENDER shows a Toast "Rendering is not available".

The render.* preferences (`RenderColumns.h`) are plain ParamSource keys at scope 0 that the app's source must serve.
The screen also reads the `"arranger"` view (ArrangerView) to know whether RENDER MODE ARRANGEMENT is available.
