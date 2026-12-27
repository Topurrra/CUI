# How CUI is built

A map of the code for people who want to change it. Read this once before your first pull request; after that, the table of contents at the top of `src/cui_internal.h` is the quickest way back to anything.

- [The shape of a frame](#the-shape-of-a-frame)
- [Where things live](#where-things-live)
- [The core ideas](#the-core-ideas)
- [How a component is written](#how-a-component-is-written)
- [Adding a component](#adding-a-component)
- [Changing code safely](#changing-code-safely)
- [Rules that keep it fast and small](#rules-that-keep-it-fast-and-small)

## The shape of a frame

CUI is immediate mode: the app describes its whole interface every frame, and CUI works out what changed. One frame goes like this.

1. **`cui_begin_frame`** (`cui_core.c`) advances time, resets the frame arena, swaps last frame's hit list and focus order into place, and works out what the pointer is over.
2. **The app's code runs.** Each component call (`cui_button`, `cui_row`, `cui_data_grid_begin`...) does three things at once:
   - reads input against **last frame's** rectangles (`cui__interact`), so a click lands on what the user saw;
   - reads and updates its **persistent state** (`cui_state`), keyed by its id;
   - adds **nodes** to this frame's layout tree (`cui__node_new`, `cui__open`, `cui__close`), with sizes, colors, text, and optionally a paint callback.
3. **`cui_end_frame`** (`cui_core.c`):
   - `cui__layout` (`cui_layout.c`) measures and places every node, resolves the reading direction, and records each id's rectangle for the next frame;
   - `cui__paint` (`cui_layout.c`) walks the tree and turns it into triangles in the draw list (`cui_draw.c`), calling paint callbacks for anything custom;
   - per-frame input is cleared, unused state is collected (`cui__state_gc`), new glyphs are uploaded.
4. **The renderer** draws the draw list: OpenGL (`src/render/cui_render_gl.c`), a GPU API (`cui_render_d3d12.c`, `_vulkan.c` or `_metal.m`, when built in), CUI's own software rasterizer (`src/render/cui_render_sw.c`), or yours. CUI only emits textured, colored triangles with a few shading modes.
5. **The app loop** (`src/platform/cui_app.c` and one backend file) presents the frame and sleeps until the next event, wakeup or animation frame.

Nothing is retained between frames except what is in `cui_state` and the previous frame's rectangles. That is why components can be plain function calls, and why a component never has to be "removed": when the app stops calling it, its state is collected a few frames later.

### Optional smooth motion

Call `cui_set_smooth_motion(ui, true)` on each participating context. The default is off. Setting the theme motion scale to zero still makes transitions immediate. Fractional wheel events stay direct. Whole wheel steps move the editor and vertical scroll areas toward a clamped destination. A new direction cancels outstanding travel. Local terminal history accumulates fractions until a whole row is available. Applications that request terminal mouse input still receive the original protocol.

The spring advances from the current position and velocity using elapsed time. Only the remaining distance is converted to float in the editor. The context holds a single active editor trajectory. There is no extra render target, worker thread or idle animation loop. See `tests/test_smooth_motion.c` for frame-rate, reversal, long-document and reduced-motion checks.

### Rendering work

Plain ASCII labels can use the font's existing advance and kerning tables once populated. Other runs use the regular glyph iterator, including mixed text, fallback glyphs, tabular figures and newlines. Shaping still takes priority. The shelf packer can split the final glyph row into a second update when it saves at least 4 KiB of texels. Resets and repacks still replace the full atlas. There is no additional cache.

The local change to `third_party/stb_image.h` removes the two temporary filter rows for an 8-bit PNG when the input and output channel counts match. Each row is reconstructed in its final location. Keep the previous-row predictor and test both direct and expanded channels when updating the decoder.

### Direct3D 12 startup on Windows

Set `async_gpu` on a normal GPU window to overlap device and pipeline creation with software rendering. The default, hidden windows, backdrop windows and screenshot captures use the synchronous path. The first software frame is presented before the driver worker starts. For a normal deferred window, Win32 temporarily skips the DWM opening transition during the first `ShowWindow` and restores transitions immediately afterwards. This leaves system preferences and subsequent minimize, restore and maximize behaviour unchanged. Once the device is ready the worker wakes the UI thread. It creates the swapchain, uploads the software textures and renders the first two GPU frames before handing the queue to the UI thread. On the tested Windows driver an earlier transfer left about 5 MiB of extra private commit. There is no permanent render thread.

In the asynchronous path, each draw reserves one aligned range for both vertex and index data. The upload grows in 64 KiB units with spare space for nearby frame sizes. When a slot of at least 512 KiB has used at most a quarter of its capacity on 90 consecutive submissions, the renderer retires its buffer after its fence completes. Subsequent uploads allocate on demand. No idle timer is involved.

During the two submissions, a request and reply event serialize access to the borrowed draw data. The window thread services synchronous Win32 messages during DXGI calls and runs all probe callbacks itself. Live resize redraws cannot reenter the exchange. A second draw is requested even for a static window so the worker can retire. Closing before the handoff completes joins the worker before releasing the window.

Between frames CUI uploads live textures in handle order, preserving holes, and creates the fallback texel last. Only a successful transfer replaces the renderer and releases the software surface. Failure leaves the software renderer usable. Query the current backend when needed since it can change after the first frame. See `tests/test_gpu_start.c`.

This path starts with one command allocator. It reuses completed work and creates another allocator on demand if a fence is still pending. Initial uploads use smaller rolling buffers and large textures can use separate staging allocations.

### Device loss and images

For Win32 Direct3D 12, setting `cui_app_desc.gpu_reset` opts into software fallback after startup. The callback runs on the window thread between frames. Discard every app-owned image handle without calling `cui_image_destroy` on it. Recreate images from source on demand. The font and emoji atlases and Markdown image cache refresh automatically. The software renderer remains active for this window. A null callback preserves existing behavior.

### Fixed-height file trees

Inside a scrolling multi-tree, use `cui_tree_skip_rows` for consecutive offscreen siblings. A single spacer reserves 30 points per row and the one-point gaps. Pass the first row’s top relative to the content origin and a callback returning each item, ID key and label. The callback runs during the call only when keyboard navigation or range selection needs the complete order. Continue building expanded containers, the viewport and a margin for scrolling. Live siblings must use the same pushed key and label as the callback.

For a fixed-width tree, `cui_tree_opts.omit_details` skips the icon and label of an offscreen leaf. Keep submitting the row for selection, drag, scrolling and keyboard navigation. Only set the flag when the caller knows the row lies outside the current viewport, including any animation. For a scroll area beside a pane splitter, `cui_scroll_opts.beside_divider` reserves the three points beyond the thumb for divider input.

### Direct3D 12 frame queue

For Windows builds with `CUI_D3D12=ON`, pass `-DCUI_D3D12_PRECOMPILE=ON` to compile both shaders once on the build host. The helper and renderer share the HLSL, entry points and compiler flags. CMake generates the DXBC header in the binary directory. Deploy only the application. Manual builds, cross builds and hosts without a shader compiler retain runtime compilation. Shader errors on a host with a compiler fail the build.

The Fluid preset decelerates into a short constant-speed finish on the last pixels of a wheel step. It uses elapsed time, DPI and motion duration. Precision input, reduced motion and Responsive retain their existing paths.

Use `cui_set_probe_with_gpu_status` to additionally distinguish DXGI occlusion and a wait that timed out or failed. Occlusion is reported only when Present returns that status. A normal return does not establish visibility.

Use `cui_set_probe_with_gpu_wait` to record the wait for swapchain capacity between `CUI_PROBE_GPU_WAIT` and `CUI_PROBE_GPU_READY`. Both marks occur within the existing presentation span. Continue using `cui_set_probe` for collectors with arrays sized through `CUI_PROBE_WAKE`. A queue wait measures pacing and scheduling together. It does not give the physical display time.

On Windows, build with `CUI_D3D12=ON`. Request `CUI_RENDERER_GPU` and set `cui_app_desc.low_latency_gpu` to prefer one queued frame on a display reporting 24 through 120 Hz, or on battery power. With vsync this uses two buffers. On AC power, unknown and higher refresh rates use three buffers with two frames available to queue. The window checks its output when it crosses monitors, the display mode changes, the system resumes or the power source changes. A change of queue depth takes effect at the next frame. The explicit latency override takes precedence. Existing callers of `cui_gpu_create` retain the original queue. A direct renderer client can call `cui_gpu_create_d3d12` to choose explicitly.

The D3D12 renderer starts each rolling upload buffer at 320 KiB. New textures of 1 MiB or more including row padding use separate staging resources retired on the command list's fence. This keeps a single large picture from permanently enlarging the buffers for vertices and glyph updates. Their bytes still count toward the minimized-window backlog limit. The renderer checks completed releases again after the existing presentation wait in case the window goes idle.

For a controlled comparison, set `CUI_D3D12_LATENCY` to `1` or `2` in the test process. The frame-latency waitable object paces submissions. An alertable completion no longer ends that wait early. Presentation probes start after command submission. These timestamps cover the application side of presentation and do not measure display scanout.

The renderer resolves DXGI, Direct3D 12 and the shader compiler from the system directory on demand. Failure during initialization returns control to the existing renderer selection path. The app can check `cui_app_is_gpu` after creation. A device reset during an active session still requires recreating the window.

## Where things live

```
include/cui/     the public API (cui.h, cui_app.h, cui_render.h, cui_icons.h); everything here is a promise
src/             the library
  cui_internal.h   what more than one source file needs (it starts with a table of contents)
  cui_core.c       context, frame lifecycle, memory, ids and state, interaction and focus
  cui_layout.c     the node tree: building, layout, direction, painting nodes
  cui_draw.c       the draw list and drawing primitives (rects, shadows, text runs)
  cui_text.c       fonts, the glyph atlas, measuring and wrapping text
  cui_theme.c      theme tokens, light and dark, accents, transitions
  cui_*.c          components, one family per file (see below)
  render/          the software and OpenGL renderers
  platform/        the app loop (cui_app.c) and window backends (Win32, Cocoa, X11, Wayland, SDL2, SDL3, GLFW, Android, iOS)
tests/           unit and interaction tests, render tests, fuzzers, the soak harness, screenshot generators
examples/        apps that use only the public API; the gallery shows every component
docs/            these guides; docs/images is generated by the tests
web/             the WebAssembly build of the docs site
tools/           generators for embedded data (fonts, emoji, bidi and joining tables)
third_party/     vendored stb headers
```

Components are grouped by family, one family per file, so a change to one component touches one file:

| File | Components |
|---|---|
| `cui_widgets.c` | text, buttons, links, badges, cards, separators, the base pieces others build on |
| `cui_controls.c` | checkbox, switch, radio, slider, segmented control, rating |
| `cui_textedit.c` | text fields and text areas, and the editing primitives the code editor reuses |
| `cui_overlay.c` | popovers, menus, dialogs, sheets, toasts, tooltips, the command palette |
| `cui_pickers.c` | select, combobox, date and time pickers, color picker |
| `cui_data.c`, `cui_grid.c`, `cui_cellgrid.c`, `cui_treetable.c` | tables, lists, trees, the data grid, the cell grid (millions of rows, drawn as text), tree tables and path bars |
| `cui_charts.c`, `cui_viz.c`, `cui_dials.c`, `cui_flame.c` | charts (with dither area fills), the pattern meter, heatmaps, gauges, knobs, faders, the flame graph, the trace viewer and the network waterfall (which share its ruler) |
| `cui_devtools.c`, `cui_devpanels.c`, `cui_devviews.c`, `cui_graph.c`, `cui_regex.c` | developer tools: key-value editor, problems panel, pipeline, test explorer, query builder, schedule picker and cron, keymap; regex tester, stack trace, request bar, feature flags, API explorer; uptime, time histogram, coverage, blame; the commit graph and the dependency graph; the regular expression engine |
| `cui_instrument.c` | instruments: the dot-matrix chart, chart annotations (also drawn by line and bar charts), the event track, the readout and the dot-matrix display, with the shared axis |
| `cui_creative.c` | creative controls: the status tag, the ratio slider, and the controls in a control well (gradient slider, step slider, palette strip, aspect ratio picker, option field with action, seed field), with the well they share |
| `cui_planning.c`, `cui_month.c`, `cui_timeline.c` | kanban, week calendar, gantt, month calendar, timeline editor |
| `cui_code.c`, `cui_code_langs.c`, `cui_editor.c`, `cui_diff.c`, `cui_hex.c`, `cui_terminal.c`, `cui_markdown.c`, `cui_mermaid.c` | code and text tools; mermaid diagrams in markdown |
| `cui_ai.c`, `cui_voice.c`, `cui_social.c`, `cui_media.c`, `cui_photo.c`, `cui_emoji.c` | AI, voice, conversation, media and image components |
| `cui_chrome.c`, `cui_dock.c`, `cui_tools.c`, `cui_nodes.c`, `cui_curves.c` | app chrome, docking, tool panels, node and curve editors |
| `cui_canvas.c` | canvas and bars: the format bar, live cursors and the presence pill, canvas controls, the result card, the selection bar |
| `cui_loading.c` | loading animations in dots: the dither styles of the spinner and the status spinner |
| `cui_actions.c`, `cui_extras.c`, `cui_disclosure.c`, `cui_motion.c`, `cui_tour.c`, `cui_files.c` | the rest, by family |

## The core ideas

**Ids.** Every interactive thing has an id, made from its label or id string and the id stack (`cui_make_id`, `cui_push_id`). The id is how a component finds its state and its last rectangle. Two things with the same id in the same scope are a bug; `cui_push_id` around repeated items fixes it.

**State.** `cui_state(ui, id, size)` returns zeroed memory that lives as long as the component keeps being called. It is collected after it goes unused (30 frames for a rectangle only, about five seconds for real data). Anything the state owns (a texture, a buffer) is freed by a function registered with `cui_state_on_free`. Components keep their state in one struct, named after the component (`cui__slider_state`).

**Nodes and layout.** A node is a box: size rules, padding, gap, direction, alignment, colors, an optional text, an optional paint callback. Containers open with `cui__open` and close with `cui__close`. Layout runs once, at the end of the frame, so a component cannot know its own size while it builds; it uses last frame's rectangle (`cui__prev_rect`) when it needs one.

**Frame memory.** `cui__frame_alloc` hands out memory that lives until the next frame starts. Paint data, copies of strings the node will draw, and per-frame scratch go there. It never needs freeing.

**Painting.** Plain boxes, borders and text are painted by the layout pass. Anything else (a chart, a knob, a selection band) sets `node->paint` and `node->paint_data`; the callback runs with the final rectangle and draws with the `cui_draw_*` primitives. Paint callbacks must not change state that the next frame's build depends on, with one exception: recording something only layout knows (the resolved reading direction) for the next frame's input.

**Floating layers.** Popovers, menus, dialogs and tooltips are nodes in their own floating roots, painted after the main tree, with their own hit testing and focus scope.

**Interaction.** Components read pointer and keyboard state through `cui__interact` (`cui_core.c`) against last frame's hit list. By default `r.clicked` fires on left mouse release when the active control is still hovered; when `cui_is_click_on_press(ui)` is true and `CUI_IF_DRAG` is not set, `r.clicked` fires on press instead and sets `ui->active_clicked` so the matching release does not fire a second time.

**Containers being built.** A begin/end component (`cui_table_begin_ex`, `cui_data_grid_begin`, `cui_kanban_begin`...) keeps what its items need in frame memory and points `ui->building.<name>` at it until its `_end`.

## How a component is written

Most components follow the same outline. Keeping to it is what makes a 170-component library readable: once you have read one, you know where to look in the others.

```c
/* one struct for everything that must survive between frames */
typedef struct { float hover, t; bool init; } cui__thing_state;

/* one struct for what the paint callback needs: built in frame memory */
typedef struct { float t, hover; cui_color on; } cui__thing_paint;

static void cui__paint_thing(cui_ctx *ui, cui_node *n, void *data) {
    cui__thing_paint *p = data;
    /* draw inside n->rect with cui_draw_* */
}

bool cui_thing_ex(cui_ctx *ui, const char *id_str, bool *value, const cui_thing_opts *o) {
    cui_thing_opts d;                       /* options: zero means default */
    memset(&d, 0, sizeof d);
    if (!o) o = &d;

    cui_id id = cui_make_id(ui, id_str);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);   /* 1. input, against last frame */
    cui__thing_state *st = cui_state(ui, id, sizeof *st);        /* 2. state */
    if (r.clicked) *value = !*value;
    cui__tween(ui, &st->t, *value ? 1.0f : 0.0f, CUI__T_STATE);

    int n = cui__node_new(ui, id);                               /* 3. nodes */
    /* sizes, colors from theme tokens (CUI_C), then the paint data */
    cui__thing_paint *p = cui__frame_alloc(ui, sizeof *p);
    p->t = st->t; p->hover = st->hover; p->on = cui__emphasis(ui);
    ui->nodes[n].paint = cui__paint_thing;
    ui->nodes[n].paint_data = p;
    return r.clicked;
}
```

and in `cui.h`, next to its siblings:

```c
typedef struct cui_thing_opts { int _; cui_size width; bool disabled; } cui_thing_opts;
CUI_API bool cui_thing_ex(cui_ctx *ui, const char *id, bool *value, const cui_thing_opts *opts);
#define cui_thing(ui, id, value, ...) cui_thing_ex((ui), (id), (value), CUI__OPTS(cui_thing_opts, __VA_ARGS__))
```

When a component grows past a screen or two, split it by phase rather than by line count: one function for input, one that builds the nodes, one per paint callback, with the values they share in one struct. A reader should be able to find "what happens on a click" or "how it is drawn" without reading the rest.

## Retained Direct3D 12 rendering

Set `cui_app_desc.retained_gpu` at creation or pass the final flag to `cui_gpu_create_d3d12_ex`. This uses a flip-sequential swapchain. Each back buffer tracks its own last successful drawing, so differences span the actual buffer rotation. Matching command streams and indices allow a comparison of the old and new triangles. The renderer clears the rectangle enclosing both sets of changed bounds and draws all overlapping layers clipped to that rectangle. An identical drawing skips both operations but still presents.

The renderer skips equal blocks at both ends of the vertex stream when comparing triangles and updating history. Indices may refer across those blocks. Clip changes stay local to one command list. The history budget is 256 KiB per back buffer. Oversized frames, allocation failure, texture changes, resizing, invalidated buffers and incompatible streams fall back to full rendering. The default flip-discard path keeps no frame copies. See `tests/test_smooth_motion.c` and `tests/test_app_screenshot.c --d3d12`.

## Motion and input

`cui_set_motion_preset(ui, CUI_MOTION_FLUID)` lengthens pane and control transitions and wheel easing. Each wheel stroke starts with an impulse capped at one line, keeps velocity on same-direction input and restarts on reversal. The final few pixels blend into a DPI-adjusted minimum step. The default `CUI_MOTION_RESPONSIVE` preserves the shorter timings. Switching does not enable animation, reset a pane or override reduced motion.

Enable optional motion with `cui_set_smooth_motion(ui, true)`. Win32 also checks the system animation preference at startup and on settings changes. Keep direct manipulation, such as dragging a splitter, tied to the pointer.

- Store a zeroed `cui_scroll_motion` per view and axis. Each visible frame, call `y = cui_scroll_advance(ui, &vertical, y, delta, max_y)`. Supply the signed movement in points, or zero when there is no wheel event. Pass the returned value back unchanged unless the view jumps. Reset the track when reusing a view for a different document. Precise events move immediately. A wheel reversal discards residual movement and a new external position cancels the old target.
- Store a zeroed `cui_reveal_motion` per pane. Call `cui_reveal_step(ui, &pane, open)` every frame, including while hidden. Round the returned fraction times the full width or height once. Use that same edge for clipping, adjacent layout and hit testing. When a neighboring element starts after fixed controls, interpolate its own starting edge to the common endpoint with the same fraction. Waiting for the pane edge to reach the controls delays the first visible response. Disable interaction as soon as the pane starts closing. Keep expensive children at their final size until the transition ends.
- For nonintegral display scales, snap the translation once with `cui__motion_pixel`. Preserve the unrounded spring state between frames. Both helpers request redraws during movement and stop at rest. There is no animation timer or texture cache to manage. See `tests/test_smooth_motion.c` and `tests/test_vt.c` for examples.

## Adding a component

1. Put it in the file of its family. A new file is for a new family, not for one component.
2. Declare it in `include/cui/cui.h` next to its siblings: an options struct whose zero value is the default, the `_ex` function, the macro, and a comment that says what it is for.
3. Use what exists: theme tokens through `CUI_C`, the emphasis color through `cui__emphasis`, font sizes through `cui__fs`, motion through the `CUI__T_*` and `CUI__SPRING_*` tokens, the shared pieces in `cui_internal.h`. If you are about to write a small helper, search `cui_internal.h` first; if it is not there and a second file needs it, put it there.
4. Support the keyboard, a reduced motion path, light and dark, phone width, and right to left (or keep it left to right with `cui__keep_ltr` if it shows code, numbers or a hand-drawn grid).
5. Add it to the gallery (`examples/gallery_ui.c` or `gallery_more.c`), give it a scene in `tests/component_shots.c`, document it in `docs/components.md` or `docs/components-more.md`, and add tests for its behavior in `tests/test_main.c`.
6. Add a line to `CHANGELOG.md`.

## Changing code safely

- **Tests:** `ctest` runs the unit and interaction tests, the render tests, the fuzzers and a short soak run. Run it with text shaping off and on (`-DCUI_TEXT_SHAPING=ON`) and under the sanitizers before a pull request.
- **Screenshots:** `cui_screenshots` and `cui_component_shots` render every gallery page and component. For a change that should not look different, render before and after and compare the files byte for byte.
- **Behavior fingerprint:** `tests/soak.c` drives an app with seeded input at a fixed time step, so runs are deterministic. With `--hash` it prints a fingerprint of every frame's draw data. A refactor that keeps behavior keeps the fingerprint; build an app against the old and the new library and compare:

  ```sh
  cc -O1 -DCUI_SOAK_NO_X11 -DSOAK_APP='"../examples/mail.c"' -I include -I src tests/soak.c build/libcui.a -lm -lpthread -ldl -o soak-mail
  ./soak-mail --minutes 2 --seed 5 --hash
  ```

  The harness only reaches what the app shows. For a component that no example uses, write a small app that shows it (a `main` that calls `cui_app_run`, in a few variants: narrow, read only, empty), build it with `-DSOAK_APP='"path/to/app.c"'` against both libraries and compare several seeds. Each library must be built with its own headers. To check that the run reaches the code you changed, break that code on purpose once: the fingerprint should change.

- **Phases:** when you split a long function, keep every `cui__interact`, `cui_state` and node call in the same order. Order is behavior: it decides ids, hit testing and state lifetimes. Name the struct the phases share after the component (`cui__tle_frame` for the timeline editor) and keep the original function as a short driver that reads top to bottom: setup, input, build, result.

- **Size:** check what a change adds to `examples/hello` in a `MinSizeRel` build. The core must not call into a component's file directly (Windows linkers keep whole files), so optional parts are reached through hooks they install themselves (see `ui->emoji_hook`).

## Rules that keep it fast and small

- A frame where nothing changed allocates nothing: use frame memory for per-frame data and `cui_state` for what persists.
- Nothing animates or polls unless it has to: what waits asks for a wakeup (`cui__wakeup_after` in components, `cui_request_wakeup` in apps) instead of redrawing every frame.
- Long lists build only the rows in view (`cui_virtual_list_begin`, the data grid, the terminal, the emoji grid).
- The software renderer redraws only tiles that changed, so a component must draw the same triangles for the same state: no randomness or time in paint callbacks unless the component is animating.
- [Performance](performance.md) describes how this is measured, with the soak harness, over hours of use.
