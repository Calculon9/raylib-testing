# Runtime Structure

Part of the repository guide; see [../REPOSITORY_GUIDE.md](../../REPOSITORY_GUIDE.md) for the index.

## Runtime Structure

`src/raylib_game.c` owns the application-level screen handler table. Only the gameplay screen is registered (the template's logo and title screens were removed); the table keeps the paired direct and transition initialisers, update/draw callbacks, and finish codes so further screens can be added.

Gameplay initialisation sets up the viewport, world/universe systems, UI systems, and editor state. Each frame generally routes input through the UI and world systems, updates simulation state, and draws the active world and UI layers.

The UI is a tree of `UIElement` nodes. Each node stores:

- authored and resolved offsets;
- child spacing and padding;
- a size mode and dimensions;
- local and screen layout boxes;
- optional type-specific data;
- parent, first-child, and next-sibling links;
- enabled, focus, dirty, draggable, and interaction state.

`UI_LayoutSubtree()` performs layout in this order:

1. Measure enabled descendants and padding.
2. Resolve the current element against its parent box.
3. Distribute immediate children according to child spacing.
4. Recursively lay out each child.

Use the shared constructors in `src/engine/ui/ui_constructors.c` and `CreateUIContainer()` when creating panel controls. They centralise palette colours, spacing, enabled state, dragging, and common text-field/button setup.

