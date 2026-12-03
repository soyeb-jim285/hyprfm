#pragma once

#include <QString>

// A local SVG figure's largest size: a plotting library's figure of many parts runs to hundreds
// of KB (its base64 in the preview's HTML a third more).
inline constexpr qsizetype kMarkdownSvgFileLimit = 1024 * 1024;

const QString &markdownSvgMarkerToken();
void warmMarkdownMathFonts();

QString renderMarkdownPreview(const QString &markdown, bool lightTheme, const QString &path);
QString renderHtmlPreview(const QString &html, bool lightTheme, const QString &path);
