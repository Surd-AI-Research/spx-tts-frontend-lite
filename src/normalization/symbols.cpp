#include "symbols.h"

namespace spx_g2p {
namespace {

constexpr SpokenSymbol symbols[]{
    {U"<=>", "双向等价", "if and only if", true}, {U"!==", "不严格等于", "is not strictly equal to", true},
    {U"===", "严格等于", "is strictly equal to", true}, {U"!=", "不等于", "is not equal to", true},
    {U"<>", "不等于", "is not equal to", true}, {U"==", "等于", "equals", true},
    {U"<=", "小于等于", "is less than or equal to", true}, {U">=", "大于等于", "is greater than or equal to", true},
    {U"&&", "且", "and", true}, {U"||", "或", "or", true}, {U"->", "指向", "points to", false},
    {U"≤", "小于等于", "is less than or equal to", true}, {U"≦", "小于等于", "is less than or equal to", true},
    {U"⩽", "小于等于", "is less than or equal to", true}, {U"⩾", "大于等于", "is greater than or equal to", true},
    {U"≥", "大于等于", "is greater than or equal to", true}, {U"≧", "大于等于", "is greater than or equal to", true},
    {U"≠", "不等于", "is not equal to", true}, {U"≮", "不小于", "is not less than", true},
    {U"≯", "不大于", "is not greater than", true}, {U"<", "小于", "is less than", true},
    {U">", "大于", "is greater than", true}, {U"=", "等于", "equals", true},
    {U"≈", "约等于", "is approximately equal to", true}, {U"≃", "约等于", "is approximately equal to", true},
    {U"≪", "远小于", "is much less than", true}, {U"≫", "远大于", "is much greater than", true},
    {U"≅", "约等于", "is approximately equal to", true}, {U"≡", "恒等于", "is identically equal to", true},
    {U"+", "加", "plus", true}, {U"-", "减", "minus", true}, {U"−", "减", "minus", true},
    {U"×", "乘以", "times", true}, {U"*", "乘以", "times", true}, {U"÷", "除以", "divided by", true},
    {U"/", "除以", "divided by", true}, {U"·", "乘以", "times", true}, {U"⋅", "乘以", "times", true},
    {U"±", "正负", "plus or minus", true}, {U"∓", "负正", "minus or plus", true},
    {U"^", "的", "to the power of", true}, {U"∝", "正比于", "is proportional to", true},
    {U"∈", "属于", "is an element of", true}, {U"∉", "不属于", "is not an element of", true},
    {U"∪", "并集", "union", true}, {U"∩", "交集", "intersection", true},
    {U"⊂", "真包含于", "is a proper subset of", true}, {U"⊆", "包含于", "is a subset of", true},
    {U"⊃", "真包含", "is a proper superset of", true}, {U"⊇", "包含", "is a superset of", true},
    {U"⇒", "推出", "implies", true}, {U"⇔", "当且仅当", "if and only if", true},
    {U"≲", "小于或约等于", "is less than or approximately equal to", true},
    {U"≳", "大于或约等于", "is greater than or approximately equal to", true},
    {U"∞", "无穷大", "infinity", false}, {U"√", "平方根", "square root of", false}, {U"∛", "立方根", "cube root of", false},
    {U"π", "圆周率", "pi", false}, {U"∑", "求和", "sum", false}, {U"∫", "积分", "integral", false},
    {U"∅", "空集", "empty set", false}, {U"²", "平方", "squared", false}, {U"³", "立方", "cubed", false},
    {U"∠", "角", "angle", false}, {U"‰", "千分号", "per mille sign", false}, {U"%", "百分号", "percent sign", false},
    {U"°", "度", "degrees", false}, {U"€", "欧元符号", "euro sign", false},
    {U"₩", "韩元符号", "won sign", false}, {U"₹", "印度卢比符号", "rupee sign", false},
    {U"₽", "卢布符号", "ruble sign", false}, {U"₺", "里拉符号", "lira sign", false},
    {U"¥", "人民币符号", "yuan sign", false}, {U"$", "美元符号", "dollar sign", false}, {U"£", "英镑符号", "pound sign", false},
    {U"→", "指向", "points to", false}, {U"←", "左箭头", "left arrow", false}, {U"↔", "双向箭头", "double headed arrow", false},
    {U"↑", "向上", "up arrow", false}, {U"↓", "向下", "down arrow", false},
    {U"#", "井号", "hash", false}, {U"@", "艾特", "at", false}, {U"&", "和", "and", false},
    {U"_", "下划线", "underscore", false}, {U"\\", "反斜杠", "backslash", false},
    {U"~", "波浪号", "tilde", false}, {U"|", "竖线", "vertical bar", false},
    {U"/", "斜杠", "slash", false}, {U"*", "星号", "asterisk", false},
    {U"©", "版权符号", "copyright sign", false}, {U"®", "注册商标", "registered trademark", false},
    {U"™", "商标", "trademark", false},
    {U"∴", "所以", "therefore", false}, {U"∵", "因为", "because", false}, {U"↦", "映射到", "maps to", false},
    {U"№", "编号", "number sign", false}, {U"‱", "万分号", "per ten thousand sign", false},
};

}  // namespace

const SpokenSymbol* spoken_symbol(std::u32string_view text, bool expression) {
    const SpokenSymbol* result = nullptr;
    for (const auto& symbol : symbols) {
        if (expression && !symbol.math) continue;
        if (result && (result->text.size() > symbol.text.size() ||
                       (result->text.size() == symbol.text.size() && (expression || symbol.math)))) continue;
        if (text.substr(0, symbol.text.size()) == symbol.text) result = &symbol;
    }
    return result;
}

}  // namespace spx_g2p
