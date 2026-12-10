#include "scene/UiHit.h"

#include <vector>

#include "ui/UiKinds.h"
#include "ui/UiTypes.h"

namespace wizengine {
namespace uihit {

bool buttonOnCanvas(const UiState::Snapshot& snap, const UiState::NodeOverrideSet& overrides,
                    int index, const ui::Rect& canvas, double px, double py, ButtonHit& hit) {
    const ui::CanvasDesc& desc = *snap.liveCanvas(index);
    const std::vector<ui::ElementDesc>& elements = snap.elementsOf(desc);
    // 性質はノードの上書きまで重ねた値（描く側・クリックの確かめと同じ口）。
    const std::vector<ui::PropSet> resolved = ui::resolveElements(elements, overrides.of(index));
    const std::vector<ui::LayoutNode> nodes = ui::layoutTree(elements, resolved, canvas);
    // 押下を受け止めるのはボタンだけ（上に重なった字や板はボタンを隠さない）。
    const int k = ui::hitTest(nodes, px, py, [&elements](int i) {
        return ui::catchesPointer(elements[std::size_t(i)]);
    });
    if (k < 0) return false;
    const ui::ElementDesc& e = elements[std::size_t(k)];
    hit.ref = snap.elementRef(index, e.id);
    hit.accepts = ui::acceptsClick(e, resolved[std::size_t(k)], nodes[std::size_t(k)].visible);
    return true;
}

UiState::Pointer pointerOver(const ButtonHit& hit, bool pressed) {
    UiState::Pointer pointer;
    if (hit.ref.canvas < 0) return pointer;
    pointer.canvas = hit.ref.canvas;
    pointer.hover = hit.ref.element;
    if (pressed) pointer.pressed = hit.ref.element;
    return pointer;
}

}  // namespace uihit
}  // namespace wizengine
