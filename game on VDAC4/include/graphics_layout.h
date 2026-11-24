// SPDX-License-Identifier: MIT
#pragma once
// NGH-201: the map-column writer is separate from the general shape writer.
// Verified against translated 051Dxx/051Exx and the native display-list captures.
#define MS_BACKGROUND_WRITER_FIRST 0x051000u
#define MS_BACKGROUND_WRITER_END 0x052000u
#define MS_PANEL_SPRITE_FIRST 301u
namespace mslug {
enum class GraphicsKind {backgrounds,sprites,panels,fonts};
constexpr GraphicsKind graphics_kind(unsigned sprite,unsigned writer){
    return writer>=MS_BACKGROUND_WRITER_FIRST&&writer<MS_BACKGROUND_WRITER_END?GraphicsKind::backgrounds:
           sprite>=MS_PANEL_SPRITE_FIRST?GraphicsKind::panels:GraphicsKind::sprites;
}
}
