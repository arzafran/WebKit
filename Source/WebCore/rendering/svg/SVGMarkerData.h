/*
 * Copyright (C) Research In Motion Limited 2010. All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * along with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#pragma once

#include "FloatConversion.h"
#include "Path.h"
#include <array>
#include <numeric>

namespace WebCore {

class RenderSVGResourceMarker;

enum class SVGMarkerType : uint8_t {
    Start,
    Middle,
    End
};

struct MarkerPosition {
    MarkerPosition(SVGMarkerType useType, const FloatPoint& useOrigin, float useAngle)
        : type(useType)
        , origin(useOrigin)
        , angle(useAngle)
    {
    }

    SVGMarkerType type;
    FloatPoint origin;
    float angle;
};

class SVGMarkerData {
public:
    SVGMarkerData(Vector<MarkerPosition>& positions, bool reverseStart)
        : m_positions(positions)
        , m_reverseStart(reverseStart)
    {
    }

    static void updateFromPathElement(SVGMarkerData& markerData, const PathElement& element)
    {
        // First update the outslope for the previous element.
        if (element.type == PathElement::Type::CloseSubpath)
            markerData.updateOutslope(markerData.m_subpathStart);
        else if (element.type != PathElement::Type::MoveToPoint)
            markerData.updateOutslope(element.points[0]);

        // Record the marker for the previous element.
        if (markerData.m_elementIndex > 0) {
            SVGMarkerType markerType = markerData.m_elementIndex == 1 ? SVGMarkerType::Start : SVGMarkerType::Middle;
            SVGMarkerType markerTypeForOrientation;
            if (markerData.m_previousType == PathElement::Type::MoveToPoint)
                markerTypeForOrientation = SVGMarkerType::Start;
            else if (element.type == PathElement::Type::MoveToPoint)
                markerTypeForOrientation = SVGMarkerType::End;
            else
                markerTypeForOrientation = markerType;
            markerData.m_positions.append(MarkerPosition(markerType, markerData.m_origin, markerData.currentAngle(markerTypeForOrientation)));
        }

        // Update our marker data for this element.
        markerData.updateMarkerDataForPathElement(element);
        markerData.m_previousType = element.type;
        ++markerData.m_elementIndex;
    }

    void pathIsDone()
    {
        m_positions.append(MarkerPosition(SVGMarkerType::End, m_origin, currentAngle(SVGMarkerType::End)));
        if (m_reverseStart && m_positions.first().type == SVGMarkerType::Start)
            m_positions.first().angle -= 180;
    }

private:
    static float bisectingAngle(double inAngle, double outAngle)
    {
        // At a reversal, take the clockwise bisector starting from the outgoing direction.
        // The angles come from single precision slopes, so a reversal can be slightly off 180 degrees.
        constexpr double reversalTolerance = 0.001;
        double turn = inAngle - outAngle;
        if (turn > 180 + reversalTolerance || turn <= -180 + reversalTolerance)
            inAngle += 360;
        return narrowPrecisionToFloat(std::midpoint(inAngle, outAngle));
    }

    float currentAngle(SVGMarkerType type)
    {
        // For details of this calculation, see: http://www.w3.org/TR/SVG/single-page.html#painting-MarkerElement
        FloatPoint inSlope(m_inslopePoints[1] - m_inslopePoints[0]);
        FloatPoint outSlope(m_outslopePoints[1] - m_outslopePoints[0]);

        double inAngle = rad2deg(inSlope.slopeAngleRadians());
        double outAngle = rad2deg(outSlope.slopeAngleRadians());

        // Both ends of a closed subpath use the bisector at the join.
        if (m_previousType == PathElement::Type::CloseSubpath && m_subpathStartIndex < m_positions.size()) {
            auto& start = m_positions[m_subpathStartIndex];
            start.angle = bisectingAngle(inAngle, start.angle);
            return start.angle;
        }

        switch (type) {
        case SVGMarkerType::Start:
            return narrowPrecisionToFloat(outAngle);
        case SVGMarkerType::Middle:
            return bisectingAngle(inAngle, outAngle);
        case SVGMarkerType::End:
            return narrowPrecisionToFloat(inAngle);
        }

        ASSERT_NOT_REACHED();
        return 0;
    }

    void updateOutslope(const FloatPoint& point)
    {
        m_outslopePoints[0] = m_origin;
        m_outslopePoints[1] = point;
    }

    void updateInslope(const FloatPoint& point)
    {
        m_inslopePoints[0] = m_origin;
        m_inslopePoints[1] = point;
    }

    void updateMarkerDataForPathElement(const PathElement& element)
    {
        auto& points = element.points;

        switch (element.type) {
        case PathElement::Type::AddQuadCurveToPoint:
            // FIXME: https://bugs.webkit.org/show_bug.cgi?id=33115 (PathElement::Type::AddQuadCurveToPoint not handled for <marker>)
            m_origin = points[1];
            break;
        case PathElement::Type::AddCurveToPoint:
            m_inslopePoints[0] = points[1];
            m_inslopePoints[1] = points[2];
            m_origin = points[2];
            break;
        case PathElement::Type::MoveToPoint:
            m_subpathStartIndex = m_positions.size();
            m_subpathStart = points[0];
            m_origin = m_subpathStart;
            updateInslope(m_origin);
            break;
        case PathElement::Type::AddLineToPoint:
            updateInslope(points[0]);
            m_origin = points[0];
            break;
        case PathElement::Type::CloseSubpath:
            if (m_origin != m_subpathStart)
                updateInslope(m_subpathStart);
            m_origin = m_subpathStart;
            break;
        }
    }

    Vector<MarkerPosition>& m_positions;
    unsigned m_elementIndex { 0 };
    size_t m_subpathStartIndex { 0 };
    FloatPoint m_origin;
    FloatPoint m_subpathStart;
    std::array<FloatPoint, 2> m_inslopePoints;
    std::array<FloatPoint, 2> m_outslopePoints;
    bool m_reverseStart;
    PathElement::Type m_previousType { PathElement::Type::MoveToPoint };
};

} // namespace WebCore
