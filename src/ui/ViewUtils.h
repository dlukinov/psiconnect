#pragma once

#include <QHeaderView>
#include <QList>

/**
 * Make an item view's header user-resizable.
 *
 * Qt's Stretch / ResizeToContents modes lay out tidily but *lock the user out*
 * of dragging column widths, which is poor manners for anything the user reads.
 * Interactive restores mouse resizing; stretch-last-section is turned off so the
 * final column is draggable too, and sections stay fixed in order (resizable,
 * not reorderable).
 *
 * @param header        the view's header() / horizontalHeader()
 * @param initialWidths optional starting widths, by column index
 */
inline void makeHeaderResizable(QHeaderView *header, const QList<int> &initialWidths = {})
{
    if (!header) return;
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    header->setSectionsMovable(false);
    for (int i = 0; i < initialWidths.size(); ++i)
        header->resizeSection(i, initialWidths.at(i));
}
