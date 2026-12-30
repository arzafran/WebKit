/*
 * Copyright (C) 2018 Igalia S.L.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "GridBaselineAlignment.h"

#include "AncestorSubgridIterator.h"
#include "BaselineAlignmentInlines.h"
#include "RenderBoxInlines.h"
#include "RenderGrid.h"
#include "RenderStyleConstants.h"

namespace WebCore {

LayoutUnit GridBaselineAlignment::logicalAscentForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType, ItemPosition position) const
{
    auto hasOrthogonalAncestorSubgrids = [&] {
        for (CheckedRef currentAncestorSubgrid : ancestorSubgridsOfGridItem(gridItem, alignmentContextType)) {
            if (currentAncestorSubgrid->isHorizontalWritingMode() != currentAncestorSubgrid->parent()->isHorizontalWritingMode())
                return true;
        }
        return false;
    };

    ExtraMarginsFromSubgrids extraMarginsFromAncestorSubgrids;
    // Items of subgrids only participate when they have a baseline of their own, which is measured from their block-start edge.
    if (!hasOrthogonalAncestorSubgrids())
        extraMarginsFromAncestorSubgrids = GridLayoutFunctions::extraMarginForSubgridAncestors(alignmentContextType, gridItem, mapSideLogicalToPhysical(gridItem.writingMode(), LogicalBoxSide::BlockStart));

    LayoutUnit ascent = ascentForGridItem(gridItem, alignmentContextType, position) + extraMarginsFromAncestorSubgrids.extraTrackStartMargin();
    return position == ItemPosition::LastBaseline ? descentForGridItem(gridItem, ascent, alignmentContextType, extraMarginsFromAncestorSubgrids) : ascent;
}

LayoutUnit GridBaselineAlignment::ascentForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType, ItemPosition position) const
{
    ASSERT(position == ItemPosition::Baseline || position == ItemPosition::LastBaseline);
    auto isParallel = isParallelToAlignmentAxisForGridItem(gridItem, alignmentContextType);
    auto gridItemMargin = isParallel ? gridItem.marginBefore(gridItem.writingMode())
        : alignmentContextType == Style::GridTrackSizingDirection::Rows ? gridItem.marginBefore(m_writingMode) : gridItem.marginStart(m_writingMode);
    if (isParallel) {
        auto baseline = position == ItemPosition::Baseline ? gridItem.firstLineBaseline() : gridItem.lastLineBaseline();
        if (baseline) {
            // https://drafts.csswg.org/css-align-3/#baseline-export
            if (gridItem.isScrollContainerX() || gridItem.isScrollContainerY())
                *baseline = std::clamp(*baseline, 0_lu, gridItem.logicalHeight());
            return gridItemMargin + *baseline;
        }
    }

    auto axis = alignmentContextType == Style::GridTrackSizingDirection::Rows ? LogicalBoxAxis::Inline : LogicalBoxAxis::Block;
    auto writingMode = BaselineAlignment::usedWritingModeForBaselineAlignment(axis, m_writingMode, gridItem.writingMode());
    auto direction = isVerticalAlignmentContext(alignmentContextType) ? BoxAxis::Vertical : BoxAxis::Horizontal;
    return gridItemMargin + BaselineAlignment::synthesizedBaseline(gridItem, BaselineAlignment::dominantBaseline(m_writingMode), writingMode, direction, BaselineSynthesisEdge::BorderBox);
}

LayoutUnit GridBaselineAlignment::descentForGridItem(const RenderBox& gridItem, LayoutUnit ascent, Style::GridTrackSizingDirection alignmentContextType, ExtraMarginsFromSubgrids extraMarginsFromAncestorSubgrids) const
{
    ASSERT(!gridItem.needsLayout());
    if (isParallelToAlignmentAxisForGridItem(gridItem, alignmentContextType))
        return extraMarginsFromAncestorSubgrids.extraTotalMargin() + gridItem.marginLogicalHeight() + gridItem.logicalHeight() - ascent;
    return gridItem.marginLogicalWidth() + gridItem.logicalWidth() - ascent;
}

bool GridBaselineAlignment::isVerticalAlignmentContext(Style::GridTrackSizingDirection alignmentContextType) const
{
    return (alignmentContextType == Style::GridTrackSizingDirection::Columns) == m_writingMode.isHorizontal();
}

bool GridBaselineAlignment::isOrthogonalGridItemForBaseline(const RenderBox& gridItem) const
{
    return m_writingMode.isOrthogonal(gridItem.writingMode());
}

bool GridBaselineAlignment::isParallelToAlignmentAxisForGridItem(const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType) const
{
    return alignmentContextType == Style::GridTrackSizingDirection::Rows ? !isOrthogonalGridItemForBaseline(gridItem) : isOrthogonalGridItemForBaseline(gridItem);
}

void GridBaselineAlignment::updateBaselineAlignmentContext(ItemPosition preference, unsigned sharedContext, const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType)
{
    ASSERT(isBaselinePosition(preference));
    ASSERT(!gridItem.needsLayout());

    // Determine this grid item's ascent with respect to its grid container.
    LayoutUnit ascent = logicalAscentForGridItem(gridItem, alignmentContextType, preference);
    // Find (or create) the baseline alignment-context perpendicular to the alignment axis, then fold this
    // item's ascent into the max ascent of the baseline-sharing group it belongs to.
    auto& contextMap = alignmentContextType == Style::GridTrackSizingDirection::Rows ? m_rowAlignmentContextStates : m_columnAlignmentContextStates;
    auto& context = contextMap.ensure(sharedContext, [&] {
        auto alignmentAxis = alignmentContextType == Style::GridTrackSizingDirection::Columns ? LogicalBoxAxis::Block : LogicalBoxAxis::Inline;
        return AlignmentContext { makeUnique<BaselineAlignmentState>(alignmentAxis, m_writingMode), { } };
    }).iterator->value;
    auto groupIndex = context.sharedGroups->sharedGroupIndex(gridItem.writingMode(), preference);
    if (groupIndex >= context.alignments.size())
        context.alignments.grow(groupIndex + 1);
    auto& alignment = context.alignments[groupIndex];
    ++alignment.alignmentSubjectCount;
    alignment.maxAscent = std::max(alignment.maxAscent, ascent);
}

std::optional<LayoutUnit> GridBaselineAlignment::baselineOffsetForGridItem(ItemPosition preference, unsigned sharedContext, const RenderBox& gridItem, Style::GridTrackSizingDirection alignmentContextType) const
{
    ASSERT(isBaselinePosition(preference));
    auto& contextMap = alignmentContextType == Style::GridTrackSizingDirection::Rows ? m_rowAlignmentContextStates : m_columnAlignmentContextStates;
    auto it = contextMap.find(sharedContext);
    ASSERT_WITH_SECURITY_IMPLICATION(it != contextMap.end());
    auto& context = it->value;
    auto groupIndex = context.sharedGroups->sharedGroupIndex(gridItem.writingMode(), preference);
    if (groupIndex >= context.alignments.size())
        return std::nullopt;
    auto& alignment = context.alignments[groupIndex];
    if (alignment.alignmentSubjectCount < 2)
        return std::nullopt;
    return alignment.maxAscent - logicalAscentForGridItem(gridItem, alignmentContextType, preference);
}

void GridBaselineAlignment::clear(Style::GridTrackSizingDirection alignmentContextType)
{
    if (alignmentContextType == Style::GridTrackSizingDirection::Rows)
        m_rowAlignmentContextStates.clear();
    else
        m_columnAlignmentContextStates.clear();
}

} // namespace WebCore
