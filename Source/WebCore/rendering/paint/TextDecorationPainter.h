/*
 * (C) 1999 Lars Knoll (knoll@kde.org)
 * (C) 2000 Dirk Mueller (mueller@kde.org)
 * Copyright (C) 2004-2017 Apple Inc. All rights reserved.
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
 *
 */

#pragma once

#include "Color.h"
#include "FloatPoint.h"
#include "GraphicsContext.h"
#include "InlineTextBoxStyle.h"
#include "RenderStyleConstants.h"
#include "StyleTextDecorationInset.h"
#include "StyleTextDecorationThickness.h"
#include "StyleTextUnderlineOffset.h"
#include <wtf/OptionSet.h>

namespace WebCore {

class FontCascade;
class RenderObject;
class TextRun;

namespace Style {
class ComputedStyle;
struct TextShadow;
}

namespace Paint {

class TextDecorationPainter {
public:
    NODELETE TextDecorationPainter(GraphicsContext&, const FontCascade&, const Style::TextShadows&, const Style::AppleColorFilter&, bool isPrinting, WritingMode);

    struct Styles {
        bool operator==(const Styles&) const;

        struct DecorationStyleAndColor {
            Color color;
            TextDecorationStyle decorationStyle { TextDecorationStyle::Solid };
            // The originating box's text-decoration-thickness, kept unresolved so each painting box can resolve it
            // against its own font size and zoom. Empty when this Styles has no originator (e.g. a default-constructed
            // override on a marked text that does not set a decoration); the painter then resolves auto against the
            // painting box.
            std::optional<Style::TextDecorationThickness> thickness;

            bool operator==(const DecorationStyleAndColor&) const = default;
        };
        DecorationStyleAndColor underline;
        DecorationStyleAndColor overline;
        DecorationStyleAndColor linethrough;

        std::optional<Style::TextUnderlineOffset> underlineOffset;

        std::optional<Style::TextDecorationInset> inset;
        BoxDecorationBreak boxDecorationBreak { BoxDecorationBreak::Slice };
    };
    struct BackgroundDecorationGeometry {
        FloatPoint textOrigin;
        FloatPoint boxOrigin;
        float width { 0.f };
        float textDecorationThickness { 0.f };
        float underlineOffset { 0.f };
        float overlineOffset { 0.f };
        float linethroughCenter { 0.f };
        WavyStrokeParameters wavyStrokeParameters;
        float wavyPhaseOriginX { 0.f };
    };
    void paintBackgroundDecorations(const Style::ComputedStyle&, const TextRun&, const BackgroundDecorationGeometry&, Style::TextDecorationLine, const Styles&, float deviceScaleFactor, const Style::TextShadow* shadowOnly = nullptr, bool suppressShadows = false);

    struct ForegroundDecorationGeometry {
        FloatPoint boxOrigin;
        float textBoxWidth { 0.f };
        float textDecorationThickness { 0.f };
        float linethroughCenter { 0.f };
        WavyStrokeParameters wavyStrokeParameters;
        float wavyPhaseOriginX { 0.f };
    };
    void paintForegroundDecorations(const Style::ComputedStyle&, const ForegroundDecorationGeometry&, const Styles&, const Style::TextShadow* shadowOnly = nullptr, bool suppressShadows = false);

    static Color decorationColor(const Style::ComputedStyle&, OptionSet<PaintBehavior> paintBehavior = { });
    static Styles stylesForRenderer(const RenderObject&, Style::TextDecorationLine requestedDecorations, bool firstLineStyle = false, OptionSet<PaintBehavior> paintBehavior = { }, std::optional<PseudoElementType> = { });
    NODELETE static Style::TextDecorationLine textDecorationsInEffectForStyle(const TextDecorationPainter::Styles&);

private:
    template<typename DrawFunction>
    void paintWithShadow(const Style::ComputedStyle&, const FloatRect& clipBounds, bool areLinesOpaque, const Style::TextShadow* shadowOnly, bool suppressShadows, DrawFunction&&);
    void paintLineThrough(const ForegroundDecorationGeometry&, const Color&, const Styles&);

    GraphicsContext& m_context;
    bool m_isPrinting { false };
    WritingMode m_writingMode;
    SUPPRESS_FORWARD_DECL_MEMBER const Style::TextShadows& m_shadow;
    SUPPRESS_FORWARD_DECL_MEMBER const Style::AppleColorFilter& m_shadowColorFilter;
    const FontCascade& m_font;
};

} // namespace Paint
} // namespace WebCore
