/**
 * Generic XML UI tree loader implementation.
 * Factory-registry pattern for declarative UI markup.
 */

#include "system/ui/ui_loader.h"
#include "system/command_system.h"
#include "system/view_host_system.h"
#include "ui/ui_constructors.h"
#include "system/ui_system.h" // Shared size / padding / layout constants
#include "system/utility_system.h"
#include "memory/cmemory.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>

// ============================================================================
// Element Builder Registry
// ============================================================================

// Maximum number of registered element types
#define MAX_REGISTERED_BUILDERS 64

// Simple error logging helper
#define LOADER_WARNING(ctx, msg) UILoader_LogWarning((ctx), (msg), __func__)
#define LOADER_ERROR(ctx, msg) UILoader_LogError((ctx), (msg), __func__)
#define LOADER_LOG(ctx, ...) UILoader_Log((ctx), __func__, __VA_ARGS__)

// Logging helpers (forward-declared so the per-load side-table helpers below, which use the
// LOADER_WARNING macro, resolve before their definitions appear further down).
static void UILoader_LogWarning(UILoaderContext *ctx, const char *msg, const char *func);
static void UILoader_LogError(UILoaderContext *ctx, const char *msg, const char *func);
static void UILoader_Log(UILoaderContext *ctx, const char *func, const char *format, ...);

// Forward-declared: the attribute parsers live below the builders, but BuildView (above them)
// uses UILoader_ParseScroll.
static void UILoader_ParseScroll(UILoaderContext *ctx, const char *scroll_str,
                                 bool *scroll_x, bool *scroll_y);

static struct {
    UIElementBuilderRegistry entries[MAX_REGISTERED_BUILDERS];
    int count;
} g_builder_registry = {0};

// ============================================================================
// Per-Load Markup Side Table
// ============================================================================
//
// The <ViewSelector>/<Option>/<View> intent cannot be fully wired during the
// single parse pass: Options precede Views in document order and the host's view
// array does not exist until after the whole tree is built. During parsing the
// builders therefore record just enough metadata here (per View: its container
// pointer, resolved ViewType and id; per Option: its button pointer and target
// view id; plus the selector container and the ViewHost's initialView), and the
// post-process functions below consume it. The table is loader-internal,
// fixed-capacity, and cleared at the start of every load so no state leaks
// between loads.

// Maximum number of Views / Options captured per load.
#define MAX_LOADED_VIEWS 32

// Captured <View>: links a view container to its resolved type and id.
typedef struct {
    UIElement *container;           // The UI_ELEMENT_VIEW container (same pointer View->container holds)
    ViewType view_type;             // Resolved ViewType from type=
    char id[MAX_UI_ELEMENT_ID];     // Preserved id= for Option/initialView resolution
    bool scrollable_x;              // Horizontal scrollability from scroll= (default false)
    bool scrollable_y;              // Vertical scrollability from scroll= (default false)
} LoadedViewEntry;

// Captured <Option>: links an enumerate button to the View id it targets.
typedef struct {
    UIElement *button;              // The enumerate button built for this Option
    char view_id[MAX_UI_ELEMENT_ID]; // Target View id from view=
} LoadedOptionEntry;

static struct {
    LoadedViewEntry views[MAX_LOADED_VIEWS];
    size_t view_count;
    LoadedOptionEntry options[MAX_LOADED_VIEWS];
    size_t option_count;
    UIElement *selector_cont;                   // The <ViewSelector> toggle-bar container
    char initial_view_id[MAX_UI_ELEMENT_ID];    // The <ViewHost> initialView attribute
} g_markup_table = {0};

/**
 * Reset the per-load markup side table.
 * Called at the start of every load entry point so no cross-load state leaks.
 */
static void UILoader_ResetMarkupTable(void)
{
    memset(&g_markup_table, 0, sizeof(g_markup_table));
}

/**
 * Record a captured View (container, resolved type, id) in the side table.
 * Overflow beyond MAX_LOADED_VIEWS is warned and ignored.
 */
static void UILoader_RecordView(UILoaderContext *ctx, UIElement *container,
                                ViewType view_type, const char *id,
                                bool scrollable_x, bool scrollable_y)
{
    if (g_markup_table.view_count >= MAX_LOADED_VIEWS)
    {
        LOADER_WARNING(ctx, "View table overflow; ignoring excess view");
        return;
    }

    LoadedViewEntry *entry = &g_markup_table.views[g_markup_table.view_count++];
    entry->container = container;
    entry->view_type = view_type;
    safe_strncpy(entry->id, id ? id : "", MAX_UI_ELEMENT_ID);
    entry->scrollable_x = scrollable_x;
    entry->scrollable_y = scrollable_y;
}

/**
 * Look up the recorded per-axis scrollability for a given view container pointer.
 * Writes both axes through the out-params; both default to false when the container
 * is not found in the side table.
 */
static void UILoader_LookupViewScrollable(const UIElement *container,
                                          bool *scrollable_x, bool *scrollable_y)
{
    for (size_t i = 0; i < g_markup_table.view_count; i++)
    {
        if (g_markup_table.views[i].container == container)
        {
            if (scrollable_x) *scrollable_x = g_markup_table.views[i].scrollable_x;
            if (scrollable_y) *scrollable_y = g_markup_table.views[i].scrollable_y;
            return;
        }
    }
    if (scrollable_x) *scrollable_x = false;
    if (scrollable_y) *scrollable_y = false;
}

/**
 * Record a captured Option (button, target view id) in the side table.
 * Overflow beyond MAX_LOADED_VIEWS is warned and ignored.
 */
static void UILoader_RecordOption(UILoaderContext *ctx, UIElement *button,
                                  const char *view_id)
{
    if (g_markup_table.option_count >= MAX_LOADED_VIEWS)
    {
        LOADER_WARNING(ctx, "Option table overflow; ignoring excess option");
        return;
    }

    LoadedOptionEntry *entry = &g_markup_table.options[g_markup_table.option_count++];
    entry->button = button;
    safe_strncpy(entry->view_id, view_id ? view_id : "", MAX_UI_ELEMENT_ID);
}

/**
 * Look up the recorded ViewType for a given view container pointer.
 * Defaults to the first ViewType (0) with a warning if the container is not found.
 */
static ViewType UILoader_LookupViewType(UILoaderContext *ctx, const UIElement *container)
{
    for (size_t i = 0; i < g_markup_table.view_count; i++)
    {
        if (g_markup_table.views[i].container == container)
        {
            return g_markup_table.views[i].view_type;
        }
    }

    LOADER_WARNING(ctx, "View container not found in table; defaulting view type");
    return (ViewType)0;
}

// ============================================================================
// Forward Declarations
// ============================================================================

static UIElement *UILoader_ParseElementNode(mxml_node_t *node, UIElement *parent, UILoaderContext *ctx);

// Parser helper functions
static const Layout *UILoader_ParseLayout(const char *layout_str);

// ============================================================================
// Logging and Validation
// ============================================================================

/**
 * Log a formatted informational message during XML loading.
 */
static void UILoader_Log(UILoaderContext *ctx, const char *func, const char *format, ...)
{
    if (!format)
        return;

    const char *source = ctx && ctx->source_file ? ctx->source_file : "<unknown>";
    char msg[512];
    va_list args;
    va_start(args, format);
    vsnprintf(msg, sizeof(msg), format, args);
    va_end(args);

    LOG_INFO("UI Loader: %s (source: %s, function: %s)", msg, source, func);
}

/**
 * Log a warning message during XML loading.
 * Used to report issues like missing bindings, unknown actions, or unrecognized attributes.
 */
static void UILoader_LogWarning(UILoaderContext *ctx, const char *msg, const char *func)
{
    if (!msg)
        return;
    
    const char *source = ctx && ctx->source_file ? ctx->source_file : "<unknown>";
    LOG_WARN("UI Loader Warning: %s (source: %s, function: %s)", msg, source, func);

    (void)source;
    (void)func;
}

/**
 * Log an error message during XML loading.
 * Used to report fatal issues like missing required attributes or parse failures.
 */
static void UILoader_LogError(UILoaderContext *ctx, const char *msg, const char *func)
{
    if (!msg)
        return;
    
    const char *source = ctx && ctx->source_file ? ctx->source_file : "<unknown>";
    LOG_ERROR("UI Loader Error: %s (source: %s, function: %s)", msg, source, func);
    
    (void)source;
    (void)func;
}

// ============================================================================
// Built-in Element Builders
// ============================================================================

/**
/**
 * Command-dispatch adapter matching BindingCommandFn (void(int, const void *)).
 *
 * The binding core is intentionally free of any command-system dependency: it stores a command
 * as an opaque int code plus a function pointer. This adapter is the UI-side bridge that casts
 * the opaque code back to a CommandType and dispatches it. Using a real adapter (rather than
 * casting ExecuteCommand to the fn-pointer type) keeps the call type-correct.
 */
static void UILoader_DispatchCommand(int code, const void *data)
{
    ExecuteCommand((CommandType)code, data);
}

/**
 * Generic click handler for declarative (XML) command buttons.
 *
 * Matches the UIEventHandler signature (void(UIElement *)) that the UI input dispatcher
 * invokes. Dispatches the button's command through its attached binding's command-sink,
 * the same symmetric binding path used for textbox read/write.
 */
static void UILoader_HandleCommandClick(UIElement *e)
{
    if (!e || !e->data.button.binding)
        return;

    // A command sink ignores the written value, so a BIND_NONE value is sufficient to trigger
    // dispatch; Binding_WriteSink routes it to the configured command fn + code.
    BindingValue none = {0};
    Binding_WriteSink(&e->data.button.binding->sink, none);
}

/**
 * Map a loader DataType to the canonical BindingValueType.
 *
 * This is the single intentional duplication of integration_system.c's file-static
 * ResolveBindingType: it keeps the loader self-contained and domain-free (it never
 * reaches across translation units for the mapping). Used only for an ADDRESS button
 * source, where the resolver reports a DataType rather than a BindingValueType.
 */
static BindingValueType UILoader_MapDataType(DataType type)
{
    switch (type)
    {
        case INT:       return BIND_INT;
        case FLOAT:     return BIND_FLOAT;
        case VECTOR2D:  return BIND_VECTOR2D;
        case VECTOR3D:  return BIND_VECTOR3D;
        case STRING64:
        case STRING128:
        case STRING256: return BIND_STRING;
        default:        return BIND_NONE;
    }
}

/**
 * Resolve a binding= attribute into the display source (and optionally a write sink) of `b`.
 *
 * Shared by BuildButton, BuildTextField and BuildTextbox so the three never drift. A source
 * (address or query) drives the live display via the per-frame refresh walk. For fields, a
 * query-paired write callback additionally makes the control editable (commit-on-ENTER through
 * Binding_Commit); buttons pass allow_write_sink=false because their sink comes from action=.
 *
 * @param node              XML element node to read binding= from
 * @param ctx               Loader context (supplies resolve_binding; may be NULL)
 * @param b                 Output Binding to populate (source/sink written in place)
 * @param have_source       Output: set true when a display source resolved
 * @param have_sink         Output: set true when a dynamic write sink resolved
 * @param data_type         In/out (may be NULL): parse/format DataType, overwritten to match an
 *                          address source
 * @param allow_write_sink  Attach the resolver's write callback as a sink when it supplies one
 */
static void UILoader_AssembleBindingSource(mxml_node_t *node, UILoaderContext *ctx,
                                           Binding *b, bool *have_source, bool *have_sink,
                                           DataType *data_type, bool allow_write_sink)
{
    *have_source = false;
    *have_sink = false;

    const char *binding_attr = mxmlElementGetAttr(node, "binding");
    if (!binding_attr)
        return;

    if (!ctx || !ctx->resolve_binding)
    {
        LOADER_WARNING(ctx, "Binding specified but resolver not available");
        return;
    }

    UIBinding src = ctx->resolve_binding(binding_attr, ctx);

    // Honour the legacy implicit contract: a non-NULL address with kind NONE means an
    // address source (an unmodified address resolver zero-inits the appended tail).
    UIBindingSourceKind k = src.kind;
    if (k == UI_BIND_SRC_NONE && src.address)
        k = UI_BIND_SRC_ADDRESS;

    if (k == UI_BIND_SRC_ADDRESS && src.address)
    {
        // Address source: read-only live label. Interpret the deref via the loader's
        // DataType -> BindingValueType map. An unmapped DataType (BIND_NONE) attaches
        // nothing and warns, mirroring BindTextboxStable's BINDING_NONE early-out.
        BindingValueType vt = UILoader_MapDataType(src.data_type);
        if (vt == BIND_NONE)
        {
            LOADER_WARNING(ctx, "Binding did not resolve");
        }
        else
        {
            b->source.kind = BIND_SRC_ADDRESS;
            b->source.value_type = vt;
            b->source.address = src.address;
            if (data_type)
                *data_type = src.data_type; // keep parse/format in step with the source
            *have_source = true;
        }
    }
    else if (k == UI_BIND_SRC_QUERY && src.query)
    {
        // Query source: live display driven by the query fn. The query owns the real
        // type; value_type is advisory.
        b->source.kind = BIND_SRC_QUERY;
        b->source.value_type = src.value_type;
        b->source.query = src.query;
        b->source.query_key = src.query_key;
        *have_source = true;
    }
    else
    {
        LOADER_WARNING(ctx, "Binding did not resolve");
    }

    // Optional dynamic WRITE sink: when the resolver returns a non-NULL write, complete the
    // dynamic shape (BindTextboxDynamic) on the SAME Binding, so the field commits on ENTER
    // through this callback. The sink's parse type is the source's advisory value_type (a dynamic
    // field reads and writes one type). With a NULL write the control stays read-only.
    if (allow_write_sink && src.write)
    {
        b->sink.kind = BIND_SINK_CALLBACK;
        b->sink.value_type = src.value_type;
        b->sink.write = src.write;
        b->sink.write_key = src.write_key;
        *have_sink = true;
    }
}

/**
 * Set a textbox control's parse/format DataType from its `type=` attribute (or from its binding source, which the
 * assemble step has already folded into `data_type`), and attach the assembled Binding when a source or sink resolved.
 * The type is set whether or not the XML carries a `binding=`: a field bound later from C (a dynamic or stable
 * binding) still needs its declared type, which also fixes its stacked height, so the two never disagree. The
 * precision uses the documented default sentinel (0). The binding is freed by DisposeUIElement's textbox cleanup, as
 * for BindTextboxStable/Dynamic bindings. Shared by BuildTextField and BuildTextbox.
 */
static void UILoader_AttachTextboxBinding(UIElement *textbox, Binding *b, DataType data_type,
                                          bool have_source, bool have_sink)
{
    textbox->data.textbox.data_type = data_type; // parse/format agrees with the declared type or the source
    if (!have_source && !have_sink)
        return;

    b->precision = 0;
    textbox->data.textbox.binding = Binding_Create(*b);
}

/**
 * Builder for <Button> elements.
 * Attributes: text (required), type (optional: "simple"/"enumerate"/"submit"),
 *             binding (optional source), action (optional sink), size (optional),
 *             width/height (optional per-axis mode "fixed|percent|fill|hug").
 *
 * Assembles ONE Binding carrying BOTH halves: a display SOURCE from binding= (resolved
 * via resolve_binding into an address or query source) and a commit SINK from action=
 * (resolved via resolve_action, else the legacy resolve_command, else a direct integer
 * code). A button with only action= is byte-identical to the previous behaviour; a
 * button with only binding= becomes a read-only live label; a button with neither gets
 * no Binding and no click handler.
 */
static UIBuildResult BuildButton(mxml_node_t *node, UIElement *parent, const UIPalette *palette,
                                 UILoaderContext *ctx, UICommonAttrs *common)
{
    const char *text = mxmlElementGetAttr(node, "text");
    if (!text)
        text = "";
    
    const char *type_attr = mxmlElementGetAttr(node, "type");
    UIElementType btn_type = UI_ELEMENT_BUTTON_SIMPLE;
    if (type_attr)
    {
        if (!strcmp(type_attr, "enumerate"))
            btn_type = UI_ELEMENT_BUTTON_ENUMERATE;
        else if (!strcmp(type_attr, "submit"))
            btn_type = UI_ELEMENT_BUTTON_SUBMIT;
    }

    // Assemble a single Binding carrying both a display source (binding=) and a commit
    // sink (action=). have_source/have_sink gate whether a Binding is attached and whether
    // a click handler is wired, preserving today's "sink => handler" rule.
    Binding b = {0};
    bool have_source = false;
    bool have_sink = false;

    // SOURCE from binding= (address or query descriptor); the button's sink comes from action=.
    UILoader_AssembleBindingSource(node, ctx, &b, &have_source, &have_sink, NULL, false);

    // SINK from action=: the opt-in widened resolver (command OR callback), else the legacy command
    // resolver, else a direct positive integer code. Command routes share one assembly below.
    const char *action_attr = mxmlElementGetAttr(node, "action");
    if (action_attr)
    {
        int command_code = 0;
        if (ctx && ctx->resolve_action)
        {
            UIAction action = ctx->resolve_action(action_attr, ctx);
            if (action.kind == UI_BIND_SINK_COMMAND && action.command_code != 0)
            {
                command_code = action.command_code;
            }
            else if (action.kind == UI_BIND_SINK_CALLBACK && action.write)
            {
                // Callback sinks also use UILoader_HandleCommandClick; rename deferred - see design section 7.
                b.sink.kind = BIND_SINK_CALLBACK;
                b.sink.write = action.write;
                b.sink.write_key = action.write_key;
                b.sink.value_type = action.value_type;
                have_sink = true;
            }
            else
            {
                LOADER_WARNING(ctx, "Unrecognised action string");
            }
        }
        else if (ctx && ctx->resolve_command)
        {
            command_code = ctx->resolve_command(action_attr, ctx);
            if (command_code == 0)
                LOADER_WARNING(ctx, "Unrecognised action string");
        }
        else
        {
            // No resolver available: try parsing the action as a direct integer code.
            char *endptr;
            long parsed = strtol(action_attr, &endptr, 10);
            if (*endptr == '\0' && parsed > 0)
                command_code = (int)parsed;
            else
                LOADER_WARNING(ctx, "Action value not a valid integer");
        }

        if (command_code != 0)
        {
            b.sink.kind = BIND_SINK_COMMAND;
            b.sink.command = UILoader_DispatchCommand;
            b.sink.command_code = command_code;
            have_sink = true;
        }
    }

    // Attach the generic command handler only when a sink exists; a source-only (read-only
    // label) or action-less button gets no handler, matching today's command-code != 0 rule.
    UIEventHandler handler = have_sink ? UILoader_HandleCommandClick : NULL;

    // Size comes from the common pass (seeded with ui_standard_button_size). The button does
    // not take an offset constructor arg, so offset stays applied POST by the skeleton
    // (offset_consumed left false); enabled is applied POST by the skeleton too.
    UIElement *button = CreateUIButtonDefault(parent, btn_type, text, common->size,
                                              ui_standard_button_padding, palette, handler, NULL, NULL);

    // Attach the assembled Binding when either half resolved. A command/callback sink is
    // fired by UILoader_HandleCommandClick; a source drives the generic refresh walk.
    // The binding is freed by DisposeUIElement's button-binding cleanup.
    if (button && (have_source || have_sink))
    {
        button->data.button.binding = Binding_Create(b);
    }

    // Single-element builder: control == outer (bind_target NULL). The skeleton stamps
    // id/enabled/offset on the button and recurses children into it, exactly as before.
    return (UIBuildResult){ .element = button };
}

/**
 * Builder for <Label> elements.
 * Attributes: text (required), style (optional: "title").
 *
 * style="title" makes a section heading: the large font, a width that HUGS the measured text
 * (ui_title_size, so a long title is never clipped) and zero padding so it starts exactly at the
 * content edge. An authored size/width/height still wins over the title size.
 */
static UIBuildResult BuildLabel(mxml_node_t *node, UIElement *parent, const UIPalette *palette,
                                UILoaderContext *ctx, UICommonAttrs *common)
{
    const char *text = mxmlElementGetAttr(node, "text");
    if (!text)
        text = "";

    bool is_title = false;
    const char *style = mxmlElementGetAttr(node, "style");
    if (style)
    {
        if (!strcmp(style, "title"))
            is_title = true;
        else
            LOADER_WARNING(ctx, "Unrecognised label style; using the default");
    }

    // Size comes from the common pass (seeded with ui_standard_control_size). Offset is
    // applied POST by the skeleton (not consumed) and enabled by the skeleton too.
    UIElement *label_elem;
    if (is_title)
    {
        bool size_authored = mxmlElementGetAttr(node, "size") || mxmlElementGetAttr(node, "width") ||
                             mxmlElementGetAttr(node, "height");
        label_elem = CreateUILabelTitleDefault(parent, text, size_authored ? common->size : ui_title_size,
                                               ui_standard_field_padding, palette);
    }
    else
    {
        label_elem = CreateUILabelDefault(parent, text, common->size,
                                          ui_standard_button_padding, palette);
    }

    // Single-element builder: control == outer. id/offset/enabled/size land on the label.
    return (UIBuildResult){ .element = label_elem };
}
/**
 * Map a <TextField>/<Textbox> type= attribute to the DataType the field parses/formats with.
 * Absent/unrecognised => FLOAT (the historic default), matching the pre-refactor behaviour.
 */
static DataType UILoader_ParseFieldDataType(const char *type_attr)
{
    if (type_attr)
    {
        if (!strcmp(type_attr, "integer"))
            return INT;
        else if (!strcmp(type_attr, "float"))
            return FLOAT;
        else if (!strcmp(type_attr, "vector2"))
            return VECTOR2D;
        else if (!strcmp(type_attr, "vector3"))
            return VECTOR3D;
        else if (!strcmp(type_attr, "text"))
            return STRING64; // Free text (for example a file path); up to 63 characters
    }
    return FLOAT;  // Default data type
}

/**
 * Map a <TextField>/<Textbox> io= attribute to the textbox IO element type.
 * Absent => UI_ELEMENT_TEXTBOX_IO (raw), the exact value hardcoded before the common-builder
 * refactor, so existing markup builds unchanged. An unrecognised value falls back to raw and
 * warns (consistent with BuildViewSelector). Shared by BuildTextField and BuildTextbox so the
 * two stay in lockstep.
 */
static UIElementType UILoader_ParseFieldIoType(UILoaderContext *ctx, const char *io_attr)
{
    UIElementType field_type = UI_ELEMENT_TEXTBOX_IO;
    if (io_attr)
    {
        if (!strcmp(io_attr, "readonly"))
            field_type = UI_ELEMENT_TEXTBOX_O;
        else if (!strcmp(io_attr, "safe"))
            field_type = UI_ELEMENT_TEXTBOX_SAFE_IO;
        else if (!strcmp(io_attr, "raw"))
            field_type = UI_ELEMENT_TEXTBOX_IO;
        else
            LOADER_WARNING(ctx, "Unrecognised io value");
    }
    return field_type;
}

// Apply an authored value= attribute: parse the string per the field's value type and seed it
// into the field, both into the bound data (when the binding has an ADDRESS source we can
// write) and into the textbox's displayed text, so the field starts at its authored value.
// `b` is the binding assembled by UILoader_AssembleBindingSource; `data_type` is the field's
// resolved parse/format DataType. No-ops when value= is absent. For a query-source or
// address-less binding the data cannot be written (nothing to write to); the display text is
// still seeded so the field shows the authored value.
static void UILoader_ApplyFieldValue(mxml_node_t *node, UIElement *textbox,
                                     const Binding *b, DataType data_type)
{
    const char *value_attr = mxmlElementGetAttr(node, "value");
    if (!value_attr || !textbox)
        return;

    // Parse the authored text into a typed BindingValue (same parser the commit path uses).
    BindingValueType vt = UILoader_MapDataType(data_type);
    if (vt == BIND_NONE)
        return;
    BindingValue parsed = {0};
    if (!Binding_ParseText(value_attr, vt, NULL, NULL, &parsed))
        return;

    // Seed the bound DATA when the source is a writable address. Reuse the symmetric sink
    // write so the store matches the commit path exactly (type-correct deref at the address).
    if (b && b->source.kind == BIND_SRC_ADDRESS && b->source.address)
    {
        BindingSink seed = {
            .kind = BIND_SINK_ADDRESS,
            .value_type = b->source.value_type,
            .address = b->source.address,
        };
        (void)Binding_WriteSink(&seed, parsed);
    }

    // Seed the DISPLAY text so the field shows its authored value immediately. Prefer a
    // binding-driven refresh (formats the just-seeded source); fall back to formatting the
    // parsed value directly when there is no readable source.
    if (b && b->source.kind != BIND_SRC_NONE)
        Binding_RefreshText(b, textbox->data.textbox.text.string, sizeof(textbox->data.textbox.text.string));
    else
        safe_strncpy(textbox->data.textbox.text.string, value_attr, MAX_LABEL_CHARS);
}
/**
 * Builder for <TextField> elements.
 * Attributes: label (required), type (integer/float/vector2), binding (optional source,
 *             optionally a dynamic write sink), io (optional: "readonly"/"safe"/"raw"),
 *             value (optional - initial value seeded into the binding + shown in the field),
 *             size (optional "w,h"), width/height (optional per-axis mode
 *             "fixed|percent|fill|hug"), offset (optional "x,y"),
 *             offset-mode (optional "fixed"/"percent"), enabled (optional),
 *             field-layout (optional: "stack" (default; "stacked" is an alias) / "inline"), unit (optional suffix text).
 * size/width/height and offset/offset-mode default to ui_standard_control_size and a zero
 * fixed offset when absent, so attribute-less markup is unchanged.
 *
 * field-layout="stack" (the default) is the stacked field layout: the label column is fixed at
 * ui_standard_textfield_label_width (the per-section longest-label pass skips the row; field-layout="inline" opts out) and a
 * type="vector2" field becomes two rows tall (control row + stack gap + control row): the label stays
 * on the first row and the control draws its x and y component boxes one above the other. The
 * control remains ONE textbox (one buffer, binding and hit area), so bindings and editing are
 * unchanged. unit= draws a muted suffix (for example "rad") inside the box, right-aligned.
 *
 * Resolves binding= through ctx->resolve_binding and ATTACHES the result to the created
 * textbox (0.1): an address source becomes a read-only live label (BIND_SRC_ADDRESS, no
 * sink - see design section 1 sink policy); a query source becomes a live display
 * (BIND_SRC_QUERY) that, when the resolver also returns a non-NULL write, becomes editable
 * via a BIND_SINK_CALLBACK (0.2). This mirrors BindTextboxStable / BindTextboxDynamic in
 * integration_system.c. The io= attribute (0.4) selects the textbox IO type, defaulting to
 * UI_ELEMENT_TEXTBOX_IO so existing markup is byte-for-byte unchanged. The loader stays
 * domain-free: it only ever handles function pointers, opaque int keys, and generic types.
 */
static UIBuildResult BuildTextField(mxml_node_t *node, UIElement *parent, const UIPalette *palette,
                                    UILoaderContext *ctx, UICommonAttrs *common)
{
    const char *label = mxmlElementGetAttr(node, "label");
    if (!label)
        label = "";

    // Map type= to the parse/format DataType and io= to the textbox IO element type (shared
    // with BuildTextbox so the two primitives stay in lockstep).
    DataType data_type = UILoader_ParseFieldDataType(mxmlElementGetAttr(node, "type"));
    UIElementType field_type = UILoader_ParseFieldIoType(ctx, mxmlElementGetAttr(node, "io"));

    // 0.1/0.2 - Resolve binding= and assemble a single Binding (shared helper).
    Binding b = {0};
    bool have_source = false;
    bool have_sink = false;
    UILoader_AssembleBindingSource(node, ctx, &b, &have_source, &have_sink, &data_type, true);

    // Size comes from the common pass (seeded with ui_standard_control_size) and is passed as
    // the ROW size. CreateUILabeledFieldDefault builds the UI_ELEMENT_TEXTFIELD row with a
    // label child and a textbox child and returns the TEXTBOX child (its public return is
    // kept as the textbox, so it is left unchanged). The row is the OUTER element the
    // <TextField> tag represents; the textbox is the inner CONTROL.
    UIElement *textbox = CreateUILabeledFieldDefault(parent, label, field_type,
                                      common->size,
                                      ui_standard_field_padding, palette);
    if (!textbox)
        return (UIBuildResult){ NULL };

    // Derive the row (UI_ELEMENT_TEXTFIELD) as the textbox's parent. CreateLabeledFieldElement
    // always AddElementToTree(textbox, field) before returning, so parent is non-NULL on
    // success; null-check defensively anyway.
    UIElement *row = textbox->parent;
    if (!row)
        return (UIBuildResult){ NULL };

    // Attach the assembled Binding + data_type to the CONTROL (textbox), not the row: the row is
    // a container and has no meaningful data.textbox.
    UILoader_AttachTextboxBinding(textbox, &b, data_type, have_source, have_sink);

    // field-layout= (stacked field layout) and unit= (inside-field suffix); see the header comment.
    // Stacked is the default; field-layout="inline" opts a row back into the label-beside-input form.
    // "stack" is the canonical spelling and "stacked" a silent alias (the same pair as layout=).
    const char *field_layout = mxmlElementGetAttr(node, "field-layout");
    const bool inline_field = field_layout && !strcmp(field_layout, "inline");
    if (field_layout && !inline_field && strcmp(field_layout, "stack") != 0 && strcmp(field_layout, "stacked") != 0)
    {
        LOADER_WARNING(ctx, "Unrecognised field-layout value; using stack");
    }
    if (!inline_field)
    {
        textbox->data.textbox.stacked_field = true;
        if (data_type == VECTOR2D || data_type == VECTOR3D)
        {
            // One control row per component (two or three) plus the standard stack gap between them; the label keeps
            // a single control row so it sits level with the x box. Only a fixed-height row can be stacked.
            UIElement *label_cell = row->first_child;
            if (row->size.height_mode == AXIS_FIXED && label_cell)
            {
                float control_height = row->size.dimensions.y;
                float rows = (data_type == VECTOR3D) ? 3.0f : 2.0f;
                row->size.dimensions.y = (rows * control_height) + ((rows - 1.0f) * ui_standard_stack_spacing.gap.y);
                label_cell->size.height_mode = AXIS_FIXED;
                label_cell->size.dimensions.y = control_height;
                textbox->data.textbox.stacked_vector = true;
            }
        }
    }

    const char *unit_attr = mxmlElementGetAttr(node, "unit");
    if (unit_attr)
    {
        safe_strncpy(textbox->data.textbox.unit, unit_attr, sizeof(textbox->data.textbox.unit));
    }

    // Seed the field from an authored value= (writes the bound data + the display text).
    UILoader_ApplyFieldValue(node, textbox, &b, data_type);

    // id-on-control (design section 7): stamp common.id onto the TEXTBOX (control) here so
    // FindById(id) returns the textbox exactly as external code (StateManager) expects. The
    // skeleton skips id-stamping for composites (control != outer), so the row carries no id.
    safe_strncpy(textbox->id, common->id, MAX_UI_ELEMENT_ID);

    // Return the ROW as outer and the TEXTBOX as the control. The skeleton applies
    // offset/enabled to the ROW and recurses children into it, so the textbox KEEPS its
    // constructor-authored {0.38,0} OFFSET_PERCENT and its AXIS_PERCENT split - the fix that
    // makes the label visible again. enabled= is applied POST by the skeleton on the row.
    return (UIBuildResult){ .element = row, .bind_target = textbox };
}

/**
 * Builder for <Textbox> elements (standalone input primitive).
 * Attributes: type (integer/float/vector2), io (optional: "readonly"/"safe"/"raw"),
 *             binding (optional source, optionally a dynamic write sink),
 *             value (optional - initial value seeded into the binding + shown),
 *             size (optional "w,h"), width/height (optional per-axis mode), offset (optional),
 *             offset-mode (optional), enabled (optional).
 *
 * Constructs a BARE textbox - the SAME UI_ELEMENT_TEXTBOX_* control <TextField> uses
 * internally - with NO label and NO row wrapper, parented straight under `parent`. It is a
 * SINGLE-element builder (control == outer), so id/offset/enabled/size land on the textbox
 * naturally and its binding/data_type target it. io=/type=/binding= are read exactly as
 * BuildTextField does (shared helpers) so the two primitives stay in lockstep.
 */
static UIBuildResult BuildTextbox(mxml_node_t *node, UIElement *parent, const UIPalette *palette,
                                  UILoaderContext *ctx, UICommonAttrs *common)
{
    if (!palette)
        palette = UIPalette_GetActive();

    // Map type= and io= via the shared helpers (identical mapping to BuildTextField).
    DataType data_type = UILoader_ParseFieldDataType(mxmlElementGetAttr(node, "type"));
    UIElementType field_type = UILoader_ParseFieldIoType(ctx, mxmlElementGetAttr(node, "io"));

    // Resolve binding= and assemble the Binding using the SAME helper as BuildTextField.
    Binding b = {0};
    bool have_source = false;
    bool have_sink = false;
    UILoader_AssembleBindingSource(node, ctx, &b, &have_source, &have_sink, &data_type, true);

    // Derive the input-cell palette colours, mirroring how CreateUILabeledFieldDefault styles
    // the row's textbox child, so a standalone <Textbox> looks like a field input cell.
    const UISurfaceStyle input_style = UIPalette_GetSurfaceStyle(palette, UI_PALETTE_SURFACE_INPUT);

    // Construct a bare textbox under `parent`, mirroring how CreateLabeledFieldElement makes
    // its textbox child (same UI_ELEMENT_TEXTBOX_* type) but with NO row and NO percent split.
    // Size comes from the common pass (seeded with ui_standard_control_size); offset is applied
    // POST by the skeleton (offset_consumed left false) so a zero fixed offset is the default.
    UIElement *textbox = CreateUIElementInTree(field_type, common->size, parent,
                                               (Offset){ZERO_VECTOR_2D, OFFSET_FIXED},
                                               ui_standard_field_padding,
                                               input_style.border, input_style.fill);
    if (!textbox)
        return (UIBuildResult){ NULL };

    textbox->border_weight = input_style.border_weight;

    // Match the row child's cosmetics: medium font in the palette's text colour and
    // vertically-centred text.
    textbox->data.textbox.font = FONT_MEDIUM_WITH_COLOUR(palette->text);
    SetUIElementTextVerticalAlignment(textbox, UI_TEXT_VERTICAL_ALIGN_CENTRE);

    // Attach the Binding + data_type to the textbox (which IS outer here, so FindById returns
    // this element naturally).
    UILoader_AttachTextboxBinding(textbox, &b, data_type, have_source, have_sink);

    // Seed the field from an authored value= (writes the bound data + the display text).
    UILoader_ApplyFieldValue(node, textbox, &b, data_type);

    // Single-element builder: control == outer. id/offset/enabled/size land on the textbox.
    return (UIBuildResult){ .element = textbox };
}

// Helper: resolve the child layout of a panel-level element (<ViewHost>/<View>). When the
// resolved flow is plain FLOW_STACKED and no gap= was authored, the panel uses the 6 px
// ui_view_stack_spacing between its top-level blocks (header, tab row, sections) instead of the
// 3 px standard gap; any other layout, or an authored gap=, is returned unchanged.
static Layout UILoader_PanelLayout(mxml_node_t *node, Layout resolved)
{
    if (resolved.flow == FLOW_STACKED && !mxmlElementGetAttr(node, "gap"))
    {
        return ui_view_stack_spacing;
    }
    return resolved;
}

/**
 * Create a container from the common attributes. Shared by every container-like builder
 * (Container, View, ViewHost, ViewSelector). Size, offset and enabled come from the common pass;
 * padding is the authored padding= when present, else `default_padding` (the builder's historic
 * inset, so attribute-less markup is unchanged). The offset is passed into the constructor, so it
 * is marked consumed (the skeleton must not re-apply it).
 */
static UIElement *UILoader_CreateContainerFromCommon(UIElement *parent, const UIPalette *palette,
                                                     UICommonAttrs *common, Vector2d default_padding,
                                                     UIPaletteSurface surface, Layout layout)
{
    Vector2d pad = common->padding_authored ? common->padding : default_padding;
    UIElement *container = CreateUIContainer(parent, common->size, common->offset, pad, palette,
                                             surface, layout, false, common->enabled);
    common->offset_consumed = true;
    return container;
}

/**
 * Builder for <Container> elements: a transparent box that groups children.
 * Attributes: size (optional "w,h"), width/height (optional per-axis mode
 *             "fixed|percent|fill|hug"), offset (optional "x,y"),
 *             offset-mode (optional "fixed"/"percent"), layout (optional),
 *             padding / surface / border (optional, generic - see the common attributes),
 *             columns (optional 1..8: with layout="inline_wrap", an equal-column button grid).
 * Children are added to the container. A container is transparent and borderless by default;
 * a boxed "section" is authored explicitly with surface="container" (and a heading is just a
 * <Label style="title"> child). (This tag supersedes the former <Section>.)
 */
static UIBuildResult BuildContainer(mxml_node_t *node, UIElement *parent,
                                    const UIPalette *palette, UILoaderContext *ctx,
                                    UICommonAttrs *common)
{
    // Size, offset, layout and enabled all come from the common pass (size seeded with
    // ui_standard_container_size); the skeleton re-asserts the same enabled value afterwards.
    // A container is a transparent layout box with the standard 3 px inset. The boxed "section"
    // look (container fill + 1 px border) and its 6 px inset are authored explicitly with
    // surface="container" padding="0.12"; both are applied by the common pass / skeleton.
    UIElement *container = UILoader_CreateContainerFromCommon(parent, palette, common,
                                ui_standard_container_padding,
                                UI_PALETTE_SURFACE_TRANSPARENT, common->layout);

    // scroll="x|y|both|none": any container may scroll its content (the renderer clips to its
    // box and UI_ClampScrollOffsets keeps the offset in range). Absent means no scrolling.
    if (container)
    {
        UILoader_ParseScroll(ctx, mxmlElementGetAttr(node, "scroll"),
                             &container->is_scrollable_x, &container->is_scrollable_y);

        // columns="N" (with layout="inline_wrap"): lay the Button children out as an N-column
        // grid (see ApplyGridColumnWidths in ui.c). Absent or invalid leaves it off.
        const char *columns_attr = mxmlElementGetAttr(node, "columns");
        if (columns_attr)
        {
            char *endptr = NULL;
            long columns = strtol(columns_attr, &endptr, 10);
            if (*endptr == '\0' && columns >= 1 && columns <= 8)
                container->grid_columns = (int)columns;
            else
                LOADER_WARNING(ctx, "columns must be an integer from 1 to 8; grid disabled");
        }
    }

    // Single-element builder: control == outer (offset consumed at construct time).
    return (UIBuildResult){ .element = container };
}

/**
 * Builder for <View> elements.
 * Attributes: id (optional), type (optional), scroll (optional "x|y|both|none"), layout (optional),
 *             width/height (optional: "fixed"/"percent"/"fill"/"hug"), size (optional "w,h"),
 *             offset (optional "x,y"), offset-mode (optional), enabled (optional).
 * Children (Containers) are added to the view container.
 *
 * width/height/size and offset default to a fill/fill container and a zero fixed offset
 * when absent (a bare <View> fills its host). The View is independent of any panel and can
 * be registered with a panel later if needed.
 */
static UIBuildResult BuildView(mxml_node_t *node, UIElement *parent,
                               const UIPalette *palette, UILoaderContext *ctx,
                               UICommonAttrs *common)
{
    // The id comes from the common pass (preserved so Options and the ViewHost's initialView
    // can resolve to this View's index after the tree is built). Size/offset/layout/enabled
    // likewise come from common (size seeded with ui_fill_container_size), so a bare <View>
    // keeps its historic "fills the host" behaviour.
    const char *view_id = common->id;

    const char *view_type_str = mxmlElementGetAttr(node, "type");
    // Honour scroll="x|y|both|none" when present (default none); applied per-axis to the
    // View struct in UILoader_CollectViewContainers once the View wrapper exists. Scroll
    // must be authored: an absent scroll= means no scrolling on either axis.
    bool scroll_x = false, scroll_y = false;
    UILoader_ParseScroll(ctx, mxmlElementGetAttr(node, "scroll"), &scroll_x, &scroll_y);

    // Resolve the type= string to a ViewType through the application-supplied
    // resolver. The generic loader never names application ViewType enums, so an
    // absent resolver or an unrecognised string defaults to the first ViewType (0)
    // with a warning.
    ViewType view_type = (ViewType)0;
    if (view_type_str && ctx && ctx->resolve_view_type)
    {
        bool resolved = false;
        ViewType resolved_type = ctx->resolve_view_type(view_type_str, &resolved, ctx);
        if (resolved)
        {
            view_type = resolved_type;
        }
        else
        {
            LOADER_WARNING(ctx, "Unrecognised view type");
        }
    }
    else if (view_type_str)
    {
        LOADER_WARNING(ctx, "View type specified but resolver not available");
    }

    LOADER_LOG(ctx, "Creating View: id=%s, type=%s, scroll_x=%s scroll_y=%s",
               view_id, view_type_str ? view_type_str : "<none>",
               scroll_x ? "true" : "false", scroll_y ? "true" : "false");
    
    // Create container with UI_ELEMENT_VIEW type so post-processor can find it. Size/offset/
    // layout/enabled all come from the common pass; the offset is consumed at construct time
    // so the skeleton does not re-apply it.
    // Padding: authored padding= when present, else zero (the parent ViewHost already supplies
    // the 6 px panel inset, so a View adds none of its own). Dark panel surface, no border
    // (style v2); layout= honoured, with the 6 px stacked default gap.
    UIElement *container = UILoader_CreateContainerFromCommon(parent, palette, common,
                                ZERO_VECTOR_2D, UI_PALETTE_SURFACE_PANEL,
                                UILoader_PanelLayout(node, common->layout));

    if (container)
    {
        container->type = UI_ELEMENT_VIEW;  // Mark for post-processor
        // Record the resolved type, id and scrollability against this exact container
        // pointer so UILoader_CollectViewContainers can stamp the correct View->type
        // and scroll flag, and the post-process pass can resolve Option/initialView
        // ids to view indices.
        UILoader_RecordView(ctx, container, view_type, view_id, scroll_x, scroll_y);
    }
    
    // Single-element builder: control == outer (offset consumed at construct time).
    return (UIBuildResult){ .element = container };
}

/**
 * Builder for <ViewSelector> elements.
 * Attributes: id (optional), type (optional)
 * Children (Options) are converted to selector buttons.
 */
static UIBuildResult BuildViewSelector(mxml_node_t *node, UIElement *parent,
                                       const UIPalette *palette, UILoaderContext *ctx,
                                       UICommonAttrs *common)
{
    // Build the toggle-bar container, mirroring the styling of
    // the tab bar convention (transparent surface, container
    // border colour, zero inline spacing). The Option children become enumerate
    // buttons; the actual ViewSelector struct is allocated later by
    // UILoader_BuildSelectorFromMarkup once all Views are known.
    const char *type_attr = mxmlElementGetAttr(node, "type");
    if (type_attr && strcmp(type_attr, "enumerate") != 0)
    {
        // Only "enumerate" selectors are wired; "hover" is reserved for later.
        LOADER_WARNING(ctx, "Unrecognised view selector type; defaulting to enumerate");
    }

    // Size and offset come from the common pass (folded into the common-owns-it model). The
    // registry seeds common.size with ui_standard_selector_container_size and the skeleton seeds
    // the zero fixed offset, so attribute-less <ViewSelector> markup is byte-for-byte unchanged.
    //
    // Child spacing (layout): the selector is AUTHORABLE now. When the markup supplies layout=,
    // honour the resolved common->layout (e.g. inline_wrap so many tabs wrap onto a second row in
    // a narrow panel); when layout= is ABSENT, keep the historic hardcoded ui_zero_inline_spacing
    // (a tight non-wrapping horizontal toggle bar) so every existing selector is unchanged. We
    // read the raw attribute to distinguish "authored" from "defaulted", because common->layout
    // defaults to STACK when layout= is absent — using it unconditionally would wrongly flip every
    // existing horizontal bar to a vertical stack. The transparent surface, zero padding and
    // colour_border styling are preserved exactly.
    const char *layout_attr = mxmlElementGetAttr(node, "layout");
    Layout selector_spacing = layout_attr ? common->layout : ui_zero_inline_spacing;
    // Padding: authored padding= when present, else the selector's historic zero inset
    // (so the default is unchanged but a selector can opt into padding).
    UIElement *toggle_cont = UILoader_CreateContainerFromCommon(parent, palette, common,
                                ZERO_VECTOR_2D, UI_PALETTE_SURFACE_TRANSPARENT, selector_spacing);

    if (toggle_cont)
    {
        // No border on the tab bar itself: borders are now drawn whenever their alpha is
        // non-zero, so the transparent surface's empty border keeps the bar unboxed.
        // Record the selector container so the post-process pass can locate it.
        g_markup_table.selector_cont = toggle_cont;
    }

    // Single-element builder: control == outer (offset consumed at construct time).
    return (UIBuildResult){ .element = toggle_cont };
}

/**
 * Builder for <Option> elements (inside ViewSelector).
 * Attributes: text (required), view (optional)
 */
static UIBuildResult BuildOption(mxml_node_t *node, UIElement *parent,
                                 const UIPalette *palette, UILoaderContext *ctx,
                                 UICommonAttrs *common)
{
    const char *text = mxmlElementGetAttr(node, "text");
    if (!text)
        text = "";

    // The target View id is recorded for later index resolution. The click
    // handler / data_bind / user_data are intentionally left NULL here: they are
    // wired by UILoader_BuildSelectorFromMarkup once the ViewSelector and its
    // view_indices backing array exist.
    const char *view_attr = mxmlElementGetAttr(node, "view");
    if (!view_attr || view_attr[0] == '\0')
    {
        LOADER_WARNING(ctx, "Option missing view target");
    }

    // Size now comes from the common pass (folded into the common-owns-it model). The
    // registry seeds common.size with ui_standard_selector_button_size, so attribute-less
    // <Option> markup is byte-for-byte unchanged; only newly-authored size/width/height take
    // effect. A button takes no offset constructor arg, so offset is applied POST by the
    // skeleton (offset_consumed left false) - identical to Button/TextField/Label. enabled is
    // likewise applied POST by the skeleton.
    UIElement *button = CreateUIButtonDefault(parent, UI_ELEMENT_BUTTON_ENUMERATE, text,
                                             common->size,
                                             ui_standard_tab_padding, palette,
                                             NULL, NULL, NULL);

    if (button)
    {
        UILoader_RecordOption(ctx, button, view_attr);
    }

    // Single-element builder: control == outer (offset applied POST by the skeleton).
    return (UIBuildResult){ .element = button };
}

/**
 * Builder for <ViewHost> elements (root of a multi-view panel markup).
 * Attributes: id (optional), layout (optional: "stacked"/"stack"/...),
 *             initial-view (optional), enabled (optional, default true),
 *             width/height (optional: "fixed"/"percent"/"fill"/"hug"), size (optional "w,h"),
 *             offset (optional "x,y"), offset-mode (optional). width/height/size and offset
 *             default to a fill/fill surface and a zero fixed offset when absent.
 *
 * Produces a plain fill-size container (NOT a UI_ELEMENT_ROOT) that becomes the
 * content host re-parented under the real ViewHostSystem root by the owning panel. The
 * viewport and scale are deliberately NOT expressed in markup: they are
 * application-specific and supplied by the application, keeping the
 * generic loader free of viewport knowledge. The initial-view id is recorded for
 * the application to resolve to a view index.
 */
static UIBuildResult BuildViewHost(mxml_node_t *node, UIElement *parent,
                                   const UIPalette *palette, UILoaderContext *ctx,
                                   UICommonAttrs *common)
{
    // id, size, offset, layout and enabled all come from the common pass (size seeded with
    // ui_fill_container_size), so a bare <ViewHost> keeps its historic behaviour of filling
    // the application-built root. The offset is consumed at construct time.
    const char *host_id = common->id;

    // Record the initial-view attribute so the owning panel can resolve it to an index.
    const char *initial_view = mxmlElementGetAttr(node, "initial-view");
    safe_strncpy(g_markup_table.initial_view_id, initial_view ? initial_view : "",
                 MAX_UI_ELEMENT_ID);

    LOADER_LOG(ctx, "Creating ViewHost: id=%s, initial-view=%s",
               host_id, initial_view ? initial_view : "<none>");

    // A plain fill-size container; the real UI_ELEMENT_ROOT is built by
    // ViewHostSystem_InitRoot and this container is re-parented under
    // it. parent is NULL at the document root.
    // Padding: authored padding= when present, else the host inset (root 0.10 + 0.02 = 6 px).
    // Dark panel surface (style v2); layout= honoured, with the 6 px stacked default gap.
    UIElement *host = UILoader_CreateContainerFromCommon(parent, palette, common,
                                ui_host_padding, UI_PALETTE_SURFACE_PANEL,
                                UILoader_PanelLayout(node, common->layout));

    // Single-element builder: control == outer (offset consumed at construct time).
    return (UIBuildResult){ .element = host };
}

// ============================================================================
// Builder Registration
// ============================================================================

void UILoader_RegisterDefaultBuilders(void)
{
    // Register all built-in element type builders. Each builder's per-type size default
    // (the exact constant it previously hardcoded) is seeded into the registry so the
    // skeleton can place it in common.size before extraction, keeping attribute-less markup
    // byte-for-byte unchanged.
    UILoader_RegisterBuilder("ViewHost", BuildViewHost, ui_fill_container_size);
    UILoader_RegisterBuilder("ViewSelector", BuildViewSelector, ui_standard_selector_container_size);
    UILoader_RegisterBuilder("Option", BuildOption, ui_standard_selector_button_size);
    UILoader_RegisterBuilder("View", BuildView, ui_fill_container_size);
    UILoader_RegisterBuilder("Container", BuildContainer, ui_standard_container_size);
    UILoader_RegisterBuilder("Button", BuildButton, ui_standard_button_size);
    UILoader_RegisterBuilder("Label", BuildLabel, ui_standard_control_size);
    UILoader_RegisterBuilder("Textbox", BuildTextbox, ui_standard_control_size);
    UILoader_RegisterBuilder("TextField", BuildTextField, ui_standard_control_size);
}

// ============================================================================
// Registry Management
// ============================================================================

bool UILoader_RegisterBuilder(const char *tag_name, UIElementBuilder builder,
                              Size default_size)
{
    if (!tag_name || !builder)
        return false;
    
    if (g_builder_registry.count >= MAX_REGISTERED_BUILDERS)
        return false;
    
    // Check for duplicate
    for (int i = 0; i < g_builder_registry.count; i++)
    {
        if (!strcmp(g_builder_registry.entries[i].tag_name, tag_name))
            return false;  // Already registered
    }
    
    g_builder_registry.entries[g_builder_registry.count].tag_name = tag_name;
    g_builder_registry.entries[g_builder_registry.count].builder = builder;
    // Store the per-type size default; the skeleton seeds common.size with this before
    // extraction so attribute-less markup keeps each element's historic default size.
    g_builder_registry.entries[g_builder_registry.count].default_size = default_size;
    g_builder_registry.count++;
    
    return true;
}

/**
 * Look up a builder by tag name.
 * @return Registry entry, or NULL if not found
 */
static const UIElementBuilderRegistry *UILoader_FindBuilder(const char *tag_name)
{
    if (!tag_name)
        return NULL;
    
    for (int i = 0; i < g_builder_registry.count; i++)
    {
        if (!strcmp(g_builder_registry.entries[i].tag_name, tag_name))
            return &g_builder_registry.entries[i];
    }
    
    return NULL;
}

// ============================================================================
// Common Attribute Extraction
// ============================================================================

// Helper: Parse layout attribute and return corresponding Layout constant
// Supported values: "stack" (canonical) / "stacked" (silent alias), "stack_wrap", "inline", "inline_wrap", "view_stack"; anything else is "stack".
static const Layout *UILoader_ParseLayout(const char *layout_str)
{
    if (!layout_str)
        return &ui_standard_stack_spacing;  // Default
    
    if (!strcmp(layout_str, "stack"))
        return &ui_standard_stack_spacing;
    else if (!strcmp(layout_str, "stacked"))
        // Alias of "stack". This is a GLOBAL alias in the shared layout parser, so
        // layout="stacked" now resolves for every element that reads layout=
        // (previously it silently defaulted to stack anyway).
        return &ui_standard_stack_spacing;
    else if (!strcmp(layout_str, "stack_wrap"))
        return &ui_standard_stack_wrap_spacing;
    else if (!strcmp(layout_str, "inline"))
        // Non-wrapping horizontal row: children flow left-to-right without wrapping, so the
        // row can exceed the parent width (enabling horizontal scroll on a scrollable parent).
        return &ui_standard_inline_spacing;
    else if (!strcmp(layout_str, "inline_wrap"))
        return &ui_standard_inline_wrap_spacing;
    else if (!strcmp(layout_str, "view_stack"))
        // Stacked column with the 6 px gap between a panel's top-level blocks (ui_view_stack_spacing),
        // for non-panel parents (e.g. the toolbar's groups) that need the same block spacing.
        return &ui_view_stack_spacing;
    
    return &ui_standard_stack_spacing;  // Default
}

// Helper: Parse the gap= attribute into a per-axis spacing vector.
// Accepts one or two space-separated floats (also tolerates comma separation to mirror the
// size= convention): a single value mirrors to both axes; two values map to x then y.
// Returns false when gap_str is NULL or no number could be parsed (caller keeps the preset
// gap); returns true and writes *out when at least one value was parsed.
static bool UILoader_ParseGap(const char *gap_str, Vector2d *out)
{
    if (!gap_str || !out)
        return false;

    float x = 0.0f, y = 0.0f;

    // Prefer the space-separated offset-pair convention; fall back to comma separation so
    // both "0.06 0.06" and "0.06,0.06" parse identically.
    int parsed = sscanf(gap_str, "%f %f", &x, &y);
    if (parsed < 2)
        parsed = sscanf(gap_str, "%f,%f", &x, &y);

    if (parsed == 2)
    {
        out->x = x;
        out->y = y;
        return true;
    }
    if (parsed == 1)
    {
        // A lone value applies to both axes.
        out->x = out->y = x;
        return true;
    }

    // Nothing parseable.
    return false;
}

// Parse one per-axis mode keyword ("fixed"|"percent"|"fill"|"hug") into an AxisSizeMode.
// *present is set true only when a recognised keyword was supplied; a NULL attribute or an
// unrecognised value leaves it false (so the caller keeps the builder's default for that
// axis). An unrecognised non-NULL value also emits a loader warning.
static AxisSizeMode UILoader_ParseAxisMode(UILoaderContext *ctx, const char *mode_str, bool *present)
{
    if (present)
        *present = false;

    if (!mode_str)
        return AXIS_FIXED;

    static const struct { const char *keyword; AxisSizeMode mode; } modes[] = {
        {"fixed", AXIS_FIXED}, {"percent", AXIS_PERCENT}, {"fill", AXIS_FILL}, {"hug", AXIS_HUG},
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
    {
        if (!strcmp(mode_str, modes[i].keyword))
        {
            if (present) *present = true;
            return modes[i].mode;
        }
    }

    LOADER_WARNING(ctx, "Unrecognised width/height mode; using element default");
    return AXIS_FIXED;
}

// Helper: Parse the scroll= attribute into per-axis scrollability.
// Accepted values: "none" (default/absent), "x", "y", "both" (alias "xy"). An
// unrecognised value is treated as "none" and warned. Writes both axes through the
// out-params so a <View> can scroll horizontally, vertically, both, or neither.
static void UILoader_ParseScroll(UILoaderContext *ctx, const char *scroll_str,
                                 bool *scroll_x, bool *scroll_y)
{
    bool x = false, y = false;
    if (scroll_str)
    {
        if (!strcmp(scroll_str, "x"))
            x = true;
        else if (!strcmp(scroll_str, "y"))
            y = true;
        else if (!strcmp(scroll_str, "both") || !strcmp(scroll_str, "xy"))
            x = y = true;
        else if (strcmp(scroll_str, "none") != 0)
            LOADER_WARNING(ctx, "Unrecognised scroll value; using none");
    }
    if (scroll_x) *scroll_x = x;
    if (scroll_y) *scroll_y = y;
}

// Helper: Parse OffsetMode from string (e.g., "fixed", "percent")
static OffsetMode UILoader_ParseOffsetMode(const char *mode_str)
{
    if (!mode_str)
        return OFFSET_FIXED;  // Default
    
    if (!strcmp(mode_str, "percent"))
        return OFFSET_PERCENT;
    
    return OFFSET_FIXED;  // Default
}

// Silent lookup of a surface role name (transparent, container, input, button, panel, danger,
// inactive, card).
// Returns true and writes *out when recognised. Shared by surface= and border=.
static bool UILoader_LookupSurface(const char *name, UIPaletteSurface *out)
{
    static const struct { const char *name; UIPaletteSurface role; } roles[] = {
        {"transparent", UI_PALETTE_SURFACE_TRANSPARENT}, {"container", UI_PALETTE_SURFACE_CONTAINER},
        {"input", UI_PALETTE_SURFACE_INPUT},             {"button", UI_PALETTE_SURFACE_BUTTON},
        {"panel", UI_PALETTE_SURFACE_PANEL},             {"danger", UI_PALETTE_SURFACE_DANGER},
        {"inactive", UI_PALETTE_SURFACE_INACTIVE},       {"card", UI_PALETTE_SURFACE_CARD},
    };
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); i++)
    {
        if (!strcmp(name, roles[i].name))
        {
            *out = roles[i].role;
            return true;
        }
    }
    return false;
}

// Helper: Map a surface= attribute string to a UIPaletteSurface role. Returns true and writes
// *out when the string is recognised; returns false (leaving *out untouched) when the attribute
// is absent/NULL so the caller keeps the element's constructor-chosen colours. An unrecognised
// non-NULL value also returns false and emits a loader warning (no override is applied).
static bool UILoader_ParseSurface(UILoaderContext *ctx, const char *surface_str, UIPaletteSurface *out)
{
    if (!surface_str)
        return false;  // Absent: leave constructor colours unchanged

    if (UILoader_LookupSurface(surface_str, out))
        return true;

    // Unrecognised value: warn and leave the constructor colours unchanged.
    LOADER_WARNING(ctx, "Unrecognised surface value; leaving element colours unchanged");
    return false;
}
// Helper: Map a border= attribute string to a border colour from the active palette. Accepts
// "none" (no border) or any surface role name (the role's palette border colour, e.g.
// "container", "input", "button"). Returns true and writes *out when recognised; returns false
// (leaving *out untouched) when the attribute is absent or unrecognised (the latter also warns),
// so the element keeps its constructor/surface-chosen border.
static bool UILoader_ParseBorder(UILoaderContext *ctx, const UIPalette *palette,
                                 const char *border_str, ColourRgba *out)
{
    if (!border_str)
        return false;

    if (!strcmp(border_str, "none"))
    {
        *out = COLOURLESS_RGBA;
        return true;
    }

    UIPaletteSurface role;
    if (!UILoader_LookupSurface(border_str, &role))
    {
        LOADER_WARNING(ctx, "Unrecognised border value; leaving element border unchanged");
        return false;
    }

    *out = UIPalette_GetSurfaceStyle(palette, role).border;
    return true;
}
// Helper: Parse a border-weight= attribute: a whole number of screen pixels in 0..UI_MAX_BORDER_WEIGHT.
// Returns true and writes *out when valid; returns false (leaving *out untouched) when absent, or
// when malformed/out of range (which also warns), so the element keeps its surface weight.
static bool UILoader_ParseBorderWeight(UILoaderContext *ctx, const char *weight_str, int *out)
{
    if (!weight_str)
        return false;

    char *end = NULL;
    long value = strtol(weight_str, &end, 10);
    if (end == weight_str || *end != '\0' || value < 0 || value > UI_MAX_BORDER_WEIGHT)
    {
        LOADER_WARNING(ctx, "border-weight must be a whole number of pixels from 0 to 16; ignored");
        return false;
    }

    *out = (int)value;
    return true;
}

// Helper: Parse size attribute (e.g., "100,50" or "100" for square)
static Vector2d UILoader_ParseSizeValues(const char *size_str)
{
    Vector2d result = {0.0f, 0.0f};
    
    if (!size_str)
        return result;
    
    // Try to parse "width,height" format
    float width = 0.0f, height = 0.0f;
    int parsed = sscanf(size_str, "%f,%f", &width, &height);
    
    if (parsed == 2)
    {
        result.x = width;
        result.y = height;
    }
    else if (parsed == 1)
    {
        // Single value: use for both width and height (square)
        result.x = width;
        result.y = width;
    }
    
    return result;
}

// Named sizes usable as size="<keyword>" in markup. Each supplies a dimension pair from one shared
// constant, so markup never repeats the pixel literals. A keyword fixes both axes like a numeric
// size= does; an axis it leaves at 0 is normally overridden by width=/height= (fill/hug).
static const struct
{
    const char *name;
    Vector2d dimensions;
} s_size_keywords[] = {
    {"icon", {UI_ICON_BUTTON_WIDTH_PX, UI_CONTROL_HEIGHT_PX}},         // toolbar tile (= ui_standard_icon_button_size)
    {"action-remove", {UI_ACTION_REMOVE_WIDTH_PX, UI_CONTROL_HEIGHT_PX}}, // COMP REMOVE button
    {"action-add", {UI_ACTION_ADD_WIDTH_PX, UI_CONTROL_HEIGHT_PX}},       // COMP ADD button
    {"header-title", {0.0f, UI_HEADER_TITLE_HEIGHT_PX}},               // header title line (width fills)
    {"header-sub", {0.0f, UI_HEADER_SUB_HEIGHT_PX}},                   // header sub line (width fills)
    {"popup", {UI_POPUP_WIDTH_PX, 0.0f}},                              // popup host (height hugs)
    {"dialog", {UI_DIALOG_WIDTH_PX, 0.0f}},                            // confirmation dialog sheet (height hugs)
};

// Look up a size keyword. Returns true and writes *out when `name` is a known keyword; false when it
// is not (the caller then parses it as numbers).
static bool UILoader_LookupSizeKeyword(const char *name, Vector2d *out)
{
    for (size_t i = 0; i < sizeof(s_size_keywords) / sizeof(s_size_keywords[0]); i++)
    {
        if (!strcmp(name, s_size_keywords[i].name))
        {
            *out = s_size_keywords[i].dimensions;
            return true;
        }
    }
    return false;
}

// ----------------------------------------------------------------------------
// Hover-hint string storage
// ----------------------------------------------------------------------------
// hint= text must outlive the mxml tree (its attribute memory is freed after load), and UI is
// reloaded on screen re-entry, so hints are interned into one fixed pool: identical strings are
// stored once, which keeps repeated loads from growing the pool. Strings live for the whole run
// and are never freed, so UIElement.hint can safely hold a plain const char *.
#define UI_HINT_POOL_BYTES 8192
static char ui_hint_pool[UI_HINT_POOL_BYTES];
static size_t ui_hint_pool_used = 0;

// Return a stable pointer to an interned copy of `text`, or NULL when the pool is exhausted.
//
//   text : NUL-terminated hint text from the markup.
static const char *UILoader_InternHint(const char *text)
{
    size_t length = strlen(text) + 1;

    // Reuse an identical previously stored string (pool is a run of NUL-terminated strings).
    size_t offset = 0;
    while (offset < ui_hint_pool_used)
    {
        const char *existing = ui_hint_pool + offset;
        size_t existing_length = strlen(existing) + 1;
        if (existing_length == length && memcmp(existing, text, length) == 0)
        {
            return existing;
        }
        offset += existing_length;
    }

    // Not found: append, unless the pool cannot hold it.
    if (ui_hint_pool_used + length > UI_HINT_POOL_BYTES)
    {
        return NULL;
    }
    char *stored = ui_hint_pool + ui_hint_pool_used;
    memcpy(stored, text, length);
    ui_hint_pool_used += length;
    return stored;
}

void UILoader_ExtractCommonAttrs(mxml_node_t *node, UILoaderContext *ctx, char *id_out,
                                 Size *size_out, Offset *offset_out,
                                 bool *enabled_out, Layout *layout_out,
                                 Vector2d *padding_out, bool *authored_out)
{
    if (!node)
        return;
    
    // Extract id
    if (id_out)
    {
        const char *id_attr = mxmlElementGetAttr(node, "id");
        if (id_attr)
            safe_strncpy(id_out, id_attr, MAX_UI_ELEMENT_ID);
        else
            id_out[0] = '\0';
    }
    
    // Extract per-axis size. Numeric size="w,h" supplies authored dimensions; width=/height=
    // supply the per-axis mode keyword. Inference per axis: explicit mode wins; else a
    // provided size= value implies AXIS_FIXED on that axis; else leave the caller's seeded
    // builder default untouched.
    if (size_out)
    {
        const char *size_attr = mxmlElementGetAttr(node, "size");
        const char *width_attr = mxmlElementGetAttr(node, "width");
        const char *height_attr = mxmlElementGetAttr(node, "height");

        // A provided size= supplies BOTH axes (ParseSizeValues mirrors a lone value to both). A
        // named keyword (see UILoader_LookupSizeKeyword) supplies a shared size, so markup never
        // repeats pixel literals that live in ui_metrics.h or ui_system.c.
        Vector2d dims = {0.0f, 0.0f};
        if (size_attr && !UILoader_LookupSizeKeyword(size_attr, &dims))
            dims = UILoader_ParseSizeValues(size_attr);
        bool has_size = (size_attr != NULL);

        bool wset = false, hset = false;
        AxisSizeMode wmode = UILoader_ParseAxisMode(ctx, width_attr, &wset);
        AxisSizeMode hmode = UILoader_ParseAxisMode(ctx, height_attr, &hset);

        // Per-axis mode inference (width and height resolved independently).
        if (wset)
            size_out->width_mode = wmode;
        else if (has_size)
            size_out->width_mode = AXIS_FIXED;
        // else: leave size_out->width_mode as the caller's builder default.

        if (hset)
            size_out->height_mode = hmode;
        else if (has_size)
            size_out->height_mode = AXIS_FIXED;
        // else: leave size_out->height_mode as the caller's builder default.

        // Only overwrite dimensions when size= actually provided numbers; otherwise keep the
        // builder default dimensions (so e.g. a Button with only width=hug keeps its authored
        // height for the FIXED axis).
        if (has_size)
            size_out->dimensions = dims;

        // A HUG axis treats dimensions > 0 as a MAX cap (see ResolveAxisExtent). A cap must
        // only exist when the author EXPLICITLY supplied one via size=; otherwise a leftover
        // builder-default dimension (e.g. ui_standard_container_size's {1.0, 0.5}) would leak
        // in as an accidental cap and clamp the hug far below its content. So when an axis
        // resolves to AXIS_HUG and no size= was authored, zero that axis's dimension to make
        // the hug uncapped (matching the old UI_SIZE_HUG_CAPPED(0, ...) width behaviour).
        if (!has_size && size_out->width_mode == AXIS_HUG)
            size_out->dimensions.x = 0.0f;
        if (!has_size && size_out->height_mode == AXIS_HUG)
            size_out->dimensions.y = 0.0f;

        // Warn when size= supplies a value for an axis whose RESOLVED mode is FILL (dead
        // value). LOADER_WARNING takes a fixed string (no varargs), so no value interpolation.
        // A zero value (e.g. a named size that only fixes one axis) has nothing to ignore.
        if (has_size && size_out->width_mode == AXIS_FILL && dims.x != 0.0f)
            LOADER_WARNING(ctx, "size= width value ignored: width mode is fill");
        if (has_size && size_out->height_mode == AXIS_FILL && dims.y != 0.0f)
            LOADER_WARNING(ctx, "size= height value ignored: height mode is fill");

        // Warn when a PERCENT fraction falls outside 0..1.
        if (size_out->width_mode == AXIS_PERCENT && (dims.x < 0.0f || dims.x > 1.0f))
            LOADER_WARNING(ctx, "width percent value outside 0..1");
        if (size_out->height_mode == AXIS_PERCENT && (dims.y < 0.0f || dims.y > 1.0f))
            LOADER_WARNING(ctx, "height percent value outside 0..1");
    }
    
    // Extract offset and offset-mode. The preferred syntax mirrors size=: a single
    // offset="x,y" (a lone "offset=v" applies to both axes) plus offset-mode="fixed|percent".
    // The older x=/y=/offset-type= attributes remain accepted as a fallback so existing
    // markup keeps working; the unified attributes win when both are present.
    if (offset_out)
    {
        float x = 0.0f, y = 0.0f;

        // Fallback: legacy per-axis x=/y=.
        const char *x_attr = mxmlElementGetAttr(node, "x");
        const char *y_attr = mxmlElementGetAttr(node, "y");
        if (x_attr)
            sscanf(x_attr, "%f", &x);
        if (y_attr)
            sscanf(y_attr, "%f", &y);

        // Preferred: unified offset="x,y" (reuses the size value parser for identical
        // "x,y" / single-value-for-both semantics). Overrides the legacy attributes.
        const char *offset_attr = mxmlElementGetAttr(node, "offset");
        if (offset_attr)
        {
            Vector2d parsed = UILoader_ParseSizeValues(offset_attr);
            x = parsed.x;
            y = parsed.y;
        }

        // offset-mode= is preferred; offset-type= is the legacy spelling.
        const char *offset_mode_attr = mxmlElementGetAttr(node, "offset-mode");
        if (!offset_mode_attr)
            offset_mode_attr = mxmlElementGetAttr(node, "offset-type");

        OffsetMode mode = UILoader_ParseOffsetMode(offset_mode_attr);
        *offset_out = (Offset){{x, y}, mode};
    }

    // Extract the inner padding (inset between the container box edge and its children's
    // content rectangle). Parses exactly like size=/offset= via UILoader_ParseSizeValues:
    // a uniform "u" => (u,u) insets all four sides equally; "h,v" insets left+right by h and
    // top+bottom by v. Units are logical game units (no conversion). Only recorded as authored
    // when padding= is actually present, so an absent attribute leaves *padding_out at the
    // caller-seeded default and the builder keeps its own default inset. No warning on
    // malformed input: UILoader_ParseSizeValues degrades to {0,0}, matching size=/offset=.
    if (padding_out)
    {
        const char *padding_attr = mxmlElementGetAttr(node, "padding");
        if (padding_attr)
        {
            *padding_out = UILoader_ParseSizeValues(padding_attr);
            if (authored_out)
                *authored_out = true;
        }
        // else: leave *padding_out as the caller-seeded default; *authored_out stays false.
    }

    // Extract enabled state
    if (enabled_out)
    {
        const char *enabled_attr = mxmlElementGetAttr(node, "enabled");
        *enabled_out = !enabled_attr || strcmp(enabled_attr, "false") != 0;  // Default true
    }

    // Extract the resolved layout from layout= (plus an optional gap= override). The preset is
    // copied BY VALUE so each element can carry its own gap without mutating the shared const
    // presets. UILoader_ParseLayout never returns NULL (defaults to &ui_standard_stack_spacing),
    // so the field is always populated. When gap= is present and parseable it overwrites only the
    // gap vector; flow and gap_mode stay as the preset's values (literal units only for now).
    if (layout_out)
    {
        *layout_out = *UILoader_ParseLayout(mxmlElementGetAttr(node, "layout"));

        const char *gap_attr = mxmlElementGetAttr(node, "gap");
        if (gap_attr)
        {
            Vector2d gap_override;
            if (UILoader_ParseGap(gap_attr, &gap_override))
                layout_out->gap = gap_override;  // override only the gap; keep flow + gap_mode
            else
                LOADER_WARNING(ctx, "Unrecognised gap= value; keeping layout preset gap");
        }
    }
}

// ============================================================================
// Tree Parsing
// ============================================================================

// Helper: write `ink` to the font colour of a Label, Button or Textbox. For a <TextField> row only
// the label child is recoloured (the input keeps its role text on its input fill). Containers and
// Views have no font and are ignored. Shared by surface text roles and inherited card text.
static void UILoader_ApplyTextColour(UIElement *outer, ColourRgba ink)
{
    // A TextField row recolours its label child only.
    UIElement *target = (outer->type == UI_ELEMENT_TEXTFIELD) ? outer->first_child : outer;
    if (!target)
        return;

    switch (target->type)
    {
    case UI_ELEMENT_LABEL:
        target->data.label.font.colour = ink;
        break;
    case UI_ELEMENT_BUTTON_SIMPLE:
    case UI_ELEMENT_BUTTON_ENUMERATE:
    case UI_ELEMENT_BUTTON_SUBMIT:
        target->data.button.font.colour = ink;
        break;
    case UI_ELEMENT_TEXTBOX_O:
    case UI_ELEMENT_TEXTBOX_IO:
    case UI_ELEMENT_TEXTBOX_SAFE_IO:
        target->data.textbox.font.colour = ink;
        break;
    default:
        break; // Containers and Views have no font.
    }
}

// Style presets for <Container> and <View> (style="..."): a named bundle of attributes that
// the markup would otherwise repeat on every sheet, card, section or chip grid. A preset only
// SUPPLIES attributes the element did not author, so any authored attribute overrides it. Applying
// one is plain attribute defaulting on the mxml node, so every later parser reads the result
// exactly as if it had been written out and there is no second code path.
typedef struct StylePreset
{
    const char *name;
    const char *tag;               // The element the preset is for ("View" or "Container").
    const char *attrs[8][2];       // name/value pairs, terminated by a NULL name.
} StylePreset;

static const StylePreset s_style_presets[] = {
    // A panel sheet: container fill, no border, 6 px padding, stacked children.
    {"sheet", "View", {{"surface", "container"}, {"border", "none"}, {"padding", "6"}, {"layout", "stack"}, {NULL, NULL}}},
    // A grouped-field card: full width, hugs its rows, card role, 6 px padding.
    {"card", "Container", {{"width", "fill"}, {"height", "hug"}, {"layout", "stack"}, {"surface", "card"}, {"padding", "6"}, {NULL, NULL}}},
    // A transparent section on the sheet (title plus chips or buttons): full width, hugs, no padding.
    {"section", "Container", {{"width", "fill"}, {"height", "hug"}, {"layout", "stack"}, {"surface", "transparent"}, {"padding", "0"}, {NULL, NULL}}},
    // A two-column chip grid: inline wrap, 5,3 gap, transparent, no padding.
    {"chip-grid", "Container", {{"layout", "inline_wrap"}, {"columns", "2"}, {"gap", "5,3"}, {"surface", "transparent"}, {"padding", "0"}, {NULL, NULL}}},
};

// Expand a style= preset on a <Container> or <View> node by setting each of its attributes the
// element did not author. An unknown name, or a preset used on the wrong tag, warns and is ignored.
static void UILoader_ApplyStylePreset(mxml_node_t *node, const char *tag, UILoaderContext *ctx)
{
    const char *style = mxmlElementGetAttr(node, "style");
    if (!style || (strcmp(tag, "Container") != 0 && strcmp(tag, "View") != 0))
    {
        return; // Label style= is handled by BuildLabel.
    }

    for (size_t i = 0; i < sizeof(s_style_presets) / sizeof(s_style_presets[0]); i++)
    {
        const StylePreset *preset = &s_style_presets[i];
        if (strcmp(style, preset->name) != 0)
        {
            continue;
        }
        if (strcmp(tag, preset->tag) != 0)
        {
            break; // Right name, wrong tag: fall through to the warning.
        }
        for (size_t a = 0; preset->attrs[a][0] != NULL; a++)
        {
            if (!mxmlElementGetAttr(node, preset->attrs[a][0]))
            {
                mxmlElementSetAttr(node, preset->attrs[a][0], preset->attrs[a][1]);
            }
        }
        return;
    }
    LOADER_WARNING(ctx, "Unrecognised style preset for this element; ignored");
}
/**
 * Recursively parse an XML element and its children, building the UIElement tree.
 */
static UIElement *UILoader_ParseElementNode(mxml_node_t *node, UIElement *parent, UILoaderContext *ctx)
{
    if (!node || mxmlGetType(node) != MXML_TYPE_ELEMENT)
        return NULL;
    
    const char *tag = mxmlGetElement(node);
    if (!tag)
        return NULL;
    
    // Look up builder for this tag
    const UIElementBuilderRegistry *builder_entry = UILoader_FindBuilder(tag);
    if (!builder_entry)
    {
        // Log warning for unknown element type
        LOADER_WARNING(ctx, "Unknown XML element type");
        return NULL;
    }

    // Expand any style= preset into attributes first, so everything below reads them normally.
    UILoader_ApplyStylePreset(node, tag, ctx);

    // --- COMMON PRE-EXTRACT (once, for every element) ------------------------
    // Seed the per-type size default from the registry, the universal zero fixed offset
    // default, and the enabled default before extraction. ExtractCommonAttrs then overwrites
    // only what the markup actually authors (and always populates layout), so attribute-less
    // markup keeps each element's historic defaults.
    UICommonAttrs common = {0};
    common.enabled = true;                                   // default; ExtractCommonAttrs re-affirms
    common.size    = builder_entry->default_size;            // per-type size default seed
    common.offset  = (Offset){{0.0f, 0.0f}, OFFSET_FIXED};   // historic universal offset default
    common.offset_consumed = false;
    common.padding = ZERO_VECTOR_2D;                         // safe base; builders apply their own default when not authored
    common.padding_authored = false;                         // set true by extraction only when padding= is present
    UILoader_ExtractCommonAttrs(node, ctx, common.id, &common.size,
                                &common.offset, &common.enabled, &common.layout,
                                &common.padding, &common.padding_authored);

    // --- DISPATCH the variable step ------------------------------------------
    // The builder reads its own special attrs, calls the right constructor (passing size
    // always; offset+layout where it needs them at construct time), sets union data /
    // bindings / side-table records, and sets common.offset_consumed if it consumed offset.
    UIBuildResult built = builder_entry->builder(node, parent, ctx->palette, ctx, &common);

    // outer: the element the tag represents (the skeleton stamps common attrs onto it and
    // recurses children into it). A NULL outer means the builder failed; abort this node.
    UIElement *outer = built.element;
    if (!outer)
    {
        // Builder returned NULL; may have logged its own errors
        return NULL;
    }

    // control: the inner element where type-specific data/bindings live. A NULL bind_target
    // means "same as outer" (every single-element builder). Only a composite (e.g.
    // TextField) sets a distinct control; the skeleton uses this to decide id placement.
    UIElement *control = built.bind_target ? built.bind_target : outer;

    // --- COMMON POST-APPLY (the remainder the builder did not consume) --------
    // id: stamp on the OUTER element for single-element builders (control == outer) at this
    // single generic choke point, so the app can later hand any element back by id via
    // UILoader_FindById. For a composite (control != outer) the builder has already stamped
    // the id on its control itself (see BuildTextField), so the skeleton must NOT also stamp
    // the row - stamping both would make FindById ambiguous (the ancestor row wins pre-order
    // and would reintroduce the TextField label bug). This is independent of the
    // <View>/<Option> side-table recording (still needed for index resolution).
    if (control == outer)
    {
        safe_strncpy(outer->id, common.id, MAX_UI_ELEMENT_ID);
    }
    // enabled: single owner, applied uniformly to OUTER here (idempotent for containers that
    // also received enabled at construct time).
    outer->is_enabled = common.enabled;
    // overflow: optional overflow="true" lets this element extend beyond its parent's content
    // box (its box dimensions are not clamped to the parent's remaining space on either axis).
    // Default false. Applied at this single generic choke point so ANY element can opt in
    // (fan-out submenus, tooltips, dropdowns). See UIElement.allow_overflow / ResolveElementBox.
    const char *overflow_attr = mxmlElementGetAttr(node, "overflow");
    outer->allow_overflow = (overflow_attr && strcmp(overflow_attr, "true") == 0);
    // surface: optional theme-safe fill/border override. Applied at this single generic choke
    // point (after the builder ran) so ANY element can opt in. An absent or unrecognised value
    // leaves the element's constructor-chosen colours untouched; a recognised value resolves the
    // role from the active palette and overrides colour_fill/colour_border.
    // Text roles: captions and field labels inside a role surface (a card) inherit that role's text
    // colour first; the element's own surface text then overrides it. The inherited state is
    // restored after the children are parsed so it never leaks to siblings.
    const bool saved_has_inherited_text = ctx->has_inherited_text;
    const ColourRgba saved_inherited_text = ctx->inherited_text;
    // Inside-a-card flag, stamped once here (the parser already tracks it as has_inherited_text) so
    // UIElement_ApplyRoleColours reads a flag instead of walking the parents every frame. Elements
    // the builder already created under this one (a composite's label and input) are inside too.
    outer->in_card = saved_has_inherited_text;
    if (saved_has_inherited_text)
    {
        UIElement_MarkDescendantsInCard(outer);
    }
    // A filled Textbox (a read-only or editable field) keeps its own ink on its own fill, so only a
    // transparent Textbox (a note drawn straight on the card) takes the card text.
    const char *own_surface = mxmlElementGetAttr(node, "surface");
    const bool is_textbox = outer->type == UI_ELEMENT_TEXTBOX_O || outer->type == UI_ELEMENT_TEXTBOX_IO ||
                            outer->type == UI_ELEMENT_TEXTBOX_SAFE_IO;
    const bool is_filled_textbox = is_textbox && !(own_surface && !strcmp(own_surface, "transparent"));
    if (ctx->has_inherited_text && !is_filled_textbox)
    {
        UILoader_ApplyTextColour(outer, ctx->inherited_text);
    }
    UIPaletteSurface surface_role;
    if (UILoader_ParseSurface(ctx, mxmlElementGetAttr(node, "surface"), &surface_role))
    {
        const UISurfaceStyle surface_style = UIPalette_GetSurfaceStyle(ctx->palette, surface_role);
        outer->colour_border = surface_style.border;
        outer->colour_fill = surface_style.fill;
        outer->border_weight = surface_style.border_weight;
        // A surface that is a control role also brings its paired text colour (button = ink on
        // amber, danger = ink on coral, card = cream on teal), so markup never picks a text colour.
        if (surface_style.has_text)
        {
            const ColourRgba surface_text = surface_style.text;
            UILoader_ApplyTextColour(outer, surface_text);
            if (surface_role == UI_PALETTE_SURFACE_CARD)
            {
                // A card's descendants share its text colour, and are marked as inside a card
                // (in_card) so their INACTIVE roles resolve to the sheet colours.
                UIElement_MarkDescendantsInCard(outer);
                ctx->has_inherited_text = true;
                ctx->inherited_text = surface_text;
            }
            else if (surface_role == UI_PALETTE_SURFACE_INACTIVE && saved_has_inherited_text)
            {
                // Inactive-in-card rule for statically authored inactive controls.
                UIElement_ApplyRoleColours(outer, ctx->palette, UI_ROLE_INACTIVE);
            }
        }
    }
    // border: optional border-colour override, applied after surface= so it can strip or recolour
    // just the border of a surface-filled element. Same generic choke point, so ANY element can
    // opt in; an absent or unrecognised value leaves the border untouched.
    ColourRgba border_colour;
    if (UILoader_ParseBorder(ctx, ctx->palette, mxmlElementGetAttr(node, "border"), &border_colour))
    {
        outer->colour_border = border_colour;
    }
    // border-weight: optional border thickness in whole screen pixels, applied last so it wins over
    // the surface role's weight. 0 hides the border line. Absent keeps the surface/constructor weight.
    int border_weight;
    if (UILoader_ParseBorderWeight(ctx, mxmlElementGetAttr(node, "border-weight"), &border_weight))
    {
        outer->border_weight = (uint8_t)border_weight;
    }
    // hint: optional static hover text for the detail strip. Applied at this single generic
    // choke point so ANY element can carry one; live values are added in C through on_hint.
    const char *hint_attr = mxmlElementGetAttr(node, "hint");
    if (hint_attr && hint_attr[0] != '\0')
    {
        outer->hint = UILoader_InternHint(hint_attr);
        if (!outer->hint)
        {
            LOADER_WARNING(ctx, "hint pool exhausted; hint ignored");
        }
    }
    // offset: apply to OUTER ONLY when the builder did not consume it at construct time, so
    // offset is applied exactly once (no double application - e.g. Section passes it into its
    // ctor). For a composite the outer is the row, so the inner control keeps its own
    // constructor-authored offset untouched.
    if (!common.offset_consumed)
    {
        outer->authored_offset = common.offset;
        outer->resolved_offset = common.offset;
    }
    // size: NOT re-applied here; it was handled at construct time via common.size.

    // Recursively parse children into the OUTER element (never the control).
    for (mxml_node_t *child = mxmlGetFirstChild(node); child; child = mxmlGetNextSibling(child))
    {
        if (mxmlGetType(child) == MXML_TYPE_ELEMENT)
        {
            UIElement *child_elem = UILoader_ParseElementNode(child, outer, ctx);
            // Child parse failures are non-fatal; continue with siblings
            (void)child_elem;
        }
    }

    // Leave the card's inherited text scope.
    ctx->has_inherited_text = saved_has_inherited_text;
    ctx->inherited_text = saved_inherited_text;

    return outer;
}

// ============================================================================
// Loader Entry Point
// ============================================================================

/**
 * Load a UI tree from an XML file. The single public entry point: the application supplies its
 * binding, command and view-type resolvers (any may be NULL) and an opaque `user_data` handed to
 * them. A NULL palette uses the active palette. Returns the root element, or NULL when the file
 * cannot be read or has no root element.
 */
UIElement *UILoader_LoadFromFileWithResolvers(const char *filepath, const UIPalette *palette, UIBindingResolver resolve_binding,
                                               UICommandResolver resolve_command, UIViewTypeResolver resolve_view_type,
                                               void *user_data)
{
    if (!filepath)
    {
        LOADER_ERROR(NULL, "File path is NULL");
        return NULL;
    }
    LOADER_LOG(NULL, "Loading UI from file: %s", filepath);

    // Clear per-load markup metadata before parsing a fresh tree.
    UILoader_ResetMarkupTable();

    mxml_node_t *tree = mxmlLoadFilename(NULL, NULL, filepath);
    if (!tree)
    {
        // mxmlLoadFilename returns NULL for file-not-found or parse errors.
        LOADER_ERROR(NULL, "Failed to load or parse XML file");
        return NULL;
    }

    // Find the document root element (skip the XML declaration and text nodes).
    mxml_node_t *root_elem = mxmlGetFirstChild(tree);
    while (root_elem && mxmlGetType(root_elem) != MXML_TYPE_ELEMENT)
    {
        root_elem = mxmlGetNextSibling(root_elem);
    }

    if (!root_elem)
    {
        LOADER_ERROR(NULL, "No root element found in XML file");
        mxmlDelete(tree);
        return NULL;
    }

    UILoaderContext ctx = {
        .root = root_elem,
        .palette = palette ? palette : UIPalette_GetActive(),
        .source_file = filepath,
        .resolve_binding = resolve_binding,
        .resolve_command = resolve_command,
        .resolve_view_type = resolve_view_type,
        .user_data = user_data,
    };

    UIElement *root = UILoader_ParseElementNode(root_elem, NULL, &ctx);
    mxmlDelete(tree);

    return root;
}
// ============================================================================
// Post-Load Processing: View Extraction
// ============================================================================

/**
 * Recursive helper: collect all View containers in the tree.
 * Finds UIElements with type==UI_ELEMENT_VIEW and creates View structs for each.
 */
static void UILoader_CollectViewContainers(UIElement *elem, View ***views_array,
                                           size_t *count, size_t *capacity)
{
    if (!elem)
        return;

    // If this element is a View container, create a View struct for it
    if (elem->type == UI_ELEMENT_VIEW)
    {
        // Resize array if needed
        if (*count >= *capacity)
        {
            *capacity = (*capacity == 0) ? 4 : *capacity * 2;
            *views_array = (View **)realloc(*views_array, sizeof(View *) * (*capacity));
        }

        // Create View wrapping this container
        View *view = AllocateBytes(sizeof(View));
        if (view)
        {
            view->container = elem;
            // Resolve the correct ViewType recorded during parsing (BuildView) by
            // looking the container pointer up in the per-load side table. The
            // container pointer stored there is this exact `elem` (no copy), so the
            // lookup is a direct pointer match. Defaults to the first ViewType with
            // a warning if the container is somehow absent.
            view->type = UILoader_LookupViewType(NULL, elem);
            view->scroll_x = 0.0f;
            view->max_scroll_x = 0.0f;
            view->content_width = 0.0f;
            view->scroll_y = 0.0f;
            view->max_scroll_y = 0.0f;
            view->content_height = 0.0f;
            // Apply the recorded scroll= flags (per axis) from the markup, syncing the
            // container flags the same way View_SetScrollableX/Y do. Scroll must be
            // authored; an absent scroll= leaves both axes off.
            bool scroll_x = false, scroll_y = false;
            UILoader_LookupViewScrollable(elem, &scroll_x, &scroll_y);
            view->is_scrollable_x = scroll_x;
            view->is_scrollable_y = scroll_y;
            elem->is_scrollable_x = scroll_x;
            elem->is_scrollable_y = scroll_y;
            
            (*views_array)[(*count)++] = view;
        }
    }

    // Recursively process children
    ForEachChild(elem, child)
    {
        UILoader_CollectViewContainers(child, views_array, count, capacity);
    }
}

/**
 * Extract all View containers from XML tree and create View structs.
 */
View **UILoader_ExtractViews(UIElement *root, size_t *out_count)
{
    if (!root || !out_count)
        return NULL;

    View **views = NULL;
    size_t count = 0;
    size_t capacity = 0;

    UILoader_CollectViewContainers(root, &views, &count, &capacity);

    *out_count = count;
    return views;
}

// ============================================================================
// Post-Load Processing: Selector / View-Index Resolution
// ============================================================================

/**
 * Find the index in host->views of the View whose source container has the given
 * id, using the per-load side table. Returns -1 when no View matches.
 *
 * The side-table view-container pointers are identical to host->views[k]->container
 * (UILoader_CollectViewContainers stores the exact tree pointer without copying),
 * so this is a direct pointer-keyed id comparison. An id-less View (empty recorded
 * id) can never match a non-empty id_string.
 */
int UILoader_ResolveViewIndexById(ViewHostSystem *host, const char *id_string)
{
    if (!host || !id_string || id_string[0] == '\0')
    {
        return -1;
    }

    for (int k = 0; k < host->views.count; k++)
    {
        View *view = *((View **)LArray_Get(&host->views, k));
        if (!view)
        {
            continue;
        }

        // Find the side-table row for this view's container, then compare its id.
        for (size_t t = 0; t < g_markup_table.view_count; t++)
        {
            if (g_markup_table.views[t].container == view->container)
            {
                if (!strcmp(g_markup_table.views[t].id, id_string))
                {
                    return k;
                }
                break;  // Container matched but id did not; no other row shares it.
            }
        }
    }

    return -1;
}

/**
 * Return the initialView id recorded from the most recent load's <ViewHost>, or
 * NULL when none was recorded.
 */
const char *UILoader_GetInitialViewId(void)
{
    return g_markup_table.initial_view_id[0] != '\0' ? g_markup_table.initial_view_id : NULL;
}

/**
 * Find the first element at or below `root` whose id= equals `id`.
 *
 * Depth-first, pre-order, first-match-wins walk mirroring the
 * UILoader_CollectViewContainers recursion. Domain-free: it compares only the
 * generic UIElement.id, so it works on any UIElement tree. Returns NULL when
 * root/id is NULL/empty or no element matches.
 */
UIElement *UILoader_FindById(UIElement *root, const char *id)
{
    // Guard NULL root and a NULL/empty id; an empty id can never name an element.
    if (!root || !id || id[0] == '\0')
        return NULL;

    // Pre-order: test this element before descending so the first match wins.
    if (strcmp(root->id, id) == 0)
        return root;

    // Recurse over children, returning the first non-NULL hit.
    ForEachChild(root, child)
    {
        UIElement *found = UILoader_FindById(child, id);
        if (found)
            return found;
    }

    return NULL;
}

/**
 * Build and register a ViewSelector on `host` from the captured <Option> metadata.
 *
 * Each Option's target view id is resolved to the index of the matching View in
 * host->views; unmatched targets default to index 0 with a warning. The selector's
 * buttons[]/view_indices[] arrays are allocated with the exact element sizes used
 * by the C-built path so DestroyPanelViewSelector's frees stay correct, and each
 * enumerate button is wired to HandleViewHostSelectorClick so
 * clicks drive ViewHostSystem_SelectView. Styling / initial selection is left to
 * the single ViewHostSystem_SelectView call the application makes afterwards.
 */
ViewSelector *UILoader_BuildSelectorFromMarkup(ViewHostSystem *host,
                                               ViewSelectionCallback callback)
{
    if (!host || g_markup_table.option_count == 0)
    {
        return NULL;
    }

    size_t count = g_markup_table.option_count;

    // Allocate the selector and its backing arrays. Element sizes match
    // what DestroyPanelViewSelector frees.
    ViewSelector *selector = AllocateBytes(sizeof(ViewSelector));
    if (!selector)
    {
        return NULL;
    }

    selector->buttons = AllocateBytes(sizeof(UIElement *) * count);
    selector->view_indices = AllocateBytes(sizeof(int) * count);
    if (!selector->buttons || !selector->view_indices)
    {
        // Release whatever was allocated on partial allocation failure.
        Deallocate((void **)&selector->buttons, sizeof(UIElement *) * count);
        Deallocate((void **)&selector->view_indices, sizeof(int) * count);
        Deallocate((void **)&selector, sizeof(ViewSelector));
        return NULL;
    }

    selector->panel = host;
    selector->count = count;
    selector->active_index = count;  // Unselected sentinel; overwritten by SelectView.
    selector->on_view_selected = callback;

    // Resolve each Option to a view index and wire its button.
    for (size_t i = 0; i < count; i++)
    {
        LoadedOptionEntry *option = &g_markup_table.options[i];

        // Resolve the Option's target view id to a view index; default to 0 + warn.
        int index = UILoader_ResolveViewIndexById(host, option->view_id);
        if (index < 0)
        {
            LOADER_WARNING(NULL, "Option view target did not resolve; defaulting to first view");
            index = 0;
        }

        selector->buttons[i] = option->button;
        selector->view_indices[i] = index;  // Resolved index (NOT a trivial 0..count-1).

        // Wire the enumerate button: click -> HandleViewHostSelectorClick -> ViewHostSystem_SelectView.
        if (option->button)
        {
            option->button->on_click = HandleViewHostSelectorClick;            // base handler
            option->button->interaction_user_data = &selector->view_indices[i]; // base opaque state
            option->button->data.button.data_bind = selector;
        }
    }

    // Register the selector so the host owns it (and frees it on destroy).
    if (!LArray_Push(&host->selectors, &selector))
    {
        Deallocate((void **)&selector->buttons, sizeof(UIElement *) * count);
        Deallocate((void **)&selector->view_indices, sizeof(int) * count);
        Deallocate((void **)&selector, sizeof(ViewSelector));
        return NULL;
    }

    return selector;
}