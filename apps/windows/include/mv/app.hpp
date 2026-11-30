#pragma once

#include <mv/core.hpp>
#include <windows.h>
#include <algorithm>
#include <cmath>

namespace mv {

enum class Command : int {
    Open = 100, OpenFolder, Reload, Refresh, Duplicates, Trash, Close,
    Undo, Redo, Cut, Copy, Paste, SelectAll,
    Previous, Next, Search, Information, ZoomIn, ZoomOut, Fit, Actual,
    RotateLeft, RotateRight, MirrorHorizontal, MirrorVertical, ResetTransform,
    Recursive, SortName, SortNameDescending, SortNewest, SortOldest, Thumbnails,
    Selection, Pick, Skip, Pending, PickedGrid, Export, AutoAdvance,
    Fullscreen, Minimize, About, RetrySave, RetryMedia, InstallCodec,
    SearchPrevious, SearchNext, SearchClose, InfoClose,
    SelectionAll, SelectionPending, SelectionPicked, SelectionSkipped,
    DuplicateAll, DuplicateExact, DuplicateSimilar, DuplicateIgnored,
    DuplicateScan, DuplicateKeep, DuplicateIgnore, DuplicateCleanup,
    DuplicateBack, Reveal, VideoPlay, VideoMute, ProgressCancel, ProgressDone,
    ProgressReveal, CopyFile, DuplicatePreview
};

struct CommandState {
    bool selection{}, duplicates{}, grid{}, current{}, decoded{}, loading{}, scanning{},
         opening{}, trashing{}, transitioning{}, modal{}, text_editing{}, ime_composing{};
    PhotoSelectionStatus status{PhotoSelectionStatus::Pending};
    bool can_mark(PhotoSelectionStatus requested) const {
        return selection && !duplicates && !grid && current && !loading && !scanning &&
            !opening && !trashing && !transitioning && !modal && !text_editing &&
            !ime_composing && status != requested &&
            (requested != PhotoSelectionStatus::Picked || decoded);
    }
};

struct WorkspaceLayout {
    RectD workspace, canvas, header, footer, thumbnails;
    bool compact_duplicates{};
};
inline bool repeatable_command(Command command) {
    // Repeating a mark would auto-advance across several photos on one key hold.
    return command==Command::Previous||command==Command::Next||command==Command::ZoomIn||command==Command::ZoomOut;
}
inline WorkspaceLayout workspace_layout(SizeD size, bool selection, bool grid,
                                         bool duplicates, bool show_thumbnails) {
    WorkspaceLayout r;
    r.workspace = {0, 0, size.width, size.height};
    double top = 0, bottom = size.height;
    if (selection || duplicates) {
        const double h = size.width < 800 ? 100 : 72;
        r.header = {0, 0, size.width, h}; top += h;
    }
    if (!duplicates && !grid && show_thumbnails && (!selection || size.height >= 500)) {
        r.thumbnails = {0, std::max(top, bottom - 112), size.width, 112}; bottom -= 112;
    }
    if (selection || duplicates) {
        r.footer = {0, std::max(top, bottom - 72), size.width, 72}; bottom -= 72;
    }
    r.canvas = {0, top, size.width, std::max(0.0, bottom - top)};
    r.compact_duplicates = duplicates && (size.width < 860 || size.height < 500);
    return r;
}

struct GridLayout {
    int columns{1};
    double cell_width{}, cell_height{}, extent{};
    std::size_t first{}, last{}; // Half-open realized interval.
};
inline GridLayout grid_layout(double width, double height, double offset, std::size_t count) {
    GridLayout g;
    g.columns = std::max(1, static_cast<int>((width - 20) / 188));
    g.cell_width = std::max(1.0, (width - 32 - (g.columns - 1) * 12) / g.columns);
    g.cell_height = std::floor(g.cell_width * .66) + 70;
    g.extent = std::ceil(static_cast<double>(count) / g.columns) * (g.cell_height + 12) + 32;
    // One viewport of overscan on each side bounds drawing and thumbnail work
    // independently of the full selection, which remains owned by the session.
    const auto first_row = std::max(0.0, std::floor((offset - height - 16) / (g.cell_height + 12)));
    const auto last_row = std::max(0.0, std::ceil((offset + 2 * height - 16) / (g.cell_height + 12)));
    g.first = std::min(count, static_cast<std::size_t>(first_row) * g.columns);
    g.last = std::min(count, static_cast<std::size_t>(last_row) * g.columns);
    return g;
}

// UI Automation obtains snapshots and dispatches actions synchronously through
// these messages. No provider keeps a pointer to the destroyed application.
inline constexpr UINT WM_MV_ACCESSIBILITY_SNAPSHOT = WM_APP + 41;
inline constexpr UINT WM_MV_ACCESSIBILITY_INVOKE = WM_APP + 42;
inline constexpr UINT WM_MV_ACCESSIBILITY_FOCUS = WM_APP + 43;
inline constexpr UINT WM_MV_ACCESSIBILITY_SET_VALUE = WM_APP + 44;
struct AccessibleNode {
    int id{};
    std::wstring name, automation_id;
    RectD bounds;
    bool enabled{true}, selected{}, toggle{}, checked{};
    int control_type{50000}; // UIA_ButtonControlTypeId.
    bool range{};
    double value{}, minimum{}, maximum{1}, small_change{.01}, large_change{.1};
};
struct AccessibilitySnapshot { std::vector<AccessibleNode> nodes; int focused_id{}; };
LRESULT accessibility_object(HWND window, WPARAM wparam, LPARAM lparam);

int run_application(HINSTANCE instance, int show, std::vector<fs::path> inputs);

} // namespace mv
