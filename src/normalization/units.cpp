#include "units.h"
#include "unit_context.h"

#include <algorithm>
#include <utility>

namespace spx_g2p {
namespace {

// Match the longest complete suffix. Tone marks and language come from the surrounding text.
constexpr UnitName units[]{
    // Length and area
    {U"Å", "埃", "angstrom", "angstroms"},
    {U"nm", "纳米", "nanometer", "nanometers"}, {U"µm", "微米", "micrometer", "micrometers"},
    {U"um", "微米", "micrometer", "micrometers"}, {U"㎛", "微米", "micrometer", "micrometers"},
    {U"mm", "毫米", "millimeter", "millimeters"}, {U"㎜", "毫米", "millimeter", "millimeters"},
    {U"cm", "厘米", "centimeter", "centimeters"}, {U"㎝", "厘米", "centimeter", "centimeters"},
    {U"dm", "分米", "decimeter", "decimeters"}, {U"m", "米", "meter", "meters"},
    {U"km", "公里", "kilometer", "kilometers"}, {U"㎞", "公里", "kilometer", "kilometers"},
    {U"in", "英寸", "inch", "inches"}, {U"inch", "英寸", "inch", "inches"}, {U"inches", "英寸", "inch", "inches"},
    {U"ft", "英尺", "foot", "feet"}, {U"yd", "码", "yard", "yards"},
    {U"mi", "英里", "mile", "miles"}, {U"nmi", "海里", "nautical mile", "nautical miles"},
    {U"µm2", "平方微米", "square micrometer", "square micrometers"}, {U"mm²", "平方毫米", "square millimeter", "square millimeters"}, {U"mm2", "平方毫米", "square millimeter", "square millimeters"},
    {U"cm²", "平方厘米", "square centimeter", "square centimeters"}, {U"cm2", "平方厘米", "square centimeter", "square centimeters"},
    {U"mm^2", "平方毫米", "square millimeter", "square millimeters"},
    {U"km^2", "平方公里", "square kilometer", "square kilometers"},
    {U"in²", "平方英寸", "square inch", "square inches"},
    {U"in^2", "平方英寸", "square inch", "square inches"},
    {U"cm^2", "平方厘米", "square centimeter", "square centimeters"},
    {U"m²", "平方米", "square meter", "square meters"}, {U"m2", "平方米", "square meter", "square meters"},
    {U"㎡", "平方米", "square meter", "square meters"}, {U"m^2", "平方米", "square meter", "square meters"},
    {U"km²", "平方公里", "square kilometer", "square kilometers"}, {U"km2", "平方公里", "square kilometer", "square kilometers"},
    {U"ft²", "平方英尺", "square foot", "square feet"}, {U"ft2", "平方英尺", "square foot", "square feet"},
    {U"ft^2", "平方英尺", "square foot", "square feet"},
    {U"sq ft", "平方英尺", "square foot", "square feet"}, {U"ha", "公顷", "hectare", "hectares"},
    {U"acre", "英亩", "acre", "acres"}, {U"acres", "英亩", "acre", "acres"},
    // Weight, volume and kitchen measures
    {U"µg", "微克", "microgram", "micrograms"}, {U"ug", "微克", "microgram", "micrograms"},
    {U"mg", "毫克", "milligram", "milligrams"}, {U"㎎", "毫克", "milligram", "milligrams"},
    {U"g", "克", "gram", "grams"}, {U"kg", "千克", "kilogram", "kilograms"}, {U"㎏", "千克", "kilogram", "kilograms"},
    {U"t", "吨", "metric ton", "metric tons"}, {U"tonne", "吨", "metric ton", "metric tons"},
    {U"lb", "磅", "pound", "pounds"}, {U"lbs", "磅", "pound", "pounds"}, {U"oz", "盎司", "ounce", "ounces"},
    {U"cwt", "英制担", "hundredweight", "hundredweight", true},
    {U"µl", "微升", "microliter", "microliters"}, {U"ul", "微升", "microliter", "microliters"},
    {U"ml", "毫升", "milliliter", "milliliters"}, {U"㎖", "毫升", "milliliter", "milliliters"},
    {U"cl", "厘升", "centiliter", "centiliters"}, {U"dl", "分升", "deciliter", "deciliters"},
    {U"l", "升", "liter", "liters"}, {U"ℓ", "升", "liter", "liters"},
    {U"cc", "立方厘米", "cubic centimeter", "cubic centimeters"},
    {U"cm³", "立方厘米", "cubic centimeter", "cubic centimeters"}, {U"cm3", "立方厘米", "cubic centimeter", "cubic centimeters"},
    {U"mm3", "立方毫米", "cubic millimeter", "cubic millimeters"}, {U"km3", "立方公里", "cubic kilometer", "cubic kilometers"},
    {U"mm³", "立方毫米", "cubic millimeter", "cubic millimeters"},
    {U"mm^3", "立方毫米", "cubic millimeter", "cubic millimeters"},
    {U"km³", "立方公里", "cubic kilometer", "cubic kilometers"},
    {U"km^3", "立方公里", "cubic kilometer", "cubic kilometers"},
    {U"in³", "立方英寸", "cubic inch", "cubic inches"},
    {U"in^3", "立方英寸", "cubic inch", "cubic inches"},
    {U"cm^3", "立方厘米", "cubic centimeter", "cubic centimeters"},
    {U"m³", "立方米", "cubic meter", "cubic meters"}, {U"m3", "立方米", "cubic meter", "cubic meters"},
    {U"㎥", "立方米", "cubic meter", "cubic meters"}, {U"m^3", "立方米", "cubic meter", "cubic meters"},
    {U"ft³", "立方英尺", "cubic foot", "cubic feet"}, {U"ft3", "立方英尺", "cubic foot", "cubic feet"},
    {U"ft^3", "立方英尺", "cubic foot", "cubic feet"},
    {U"fl oz", "液量盎司", "fluid ounce", "fluid ounces"}, {U"floz", "液量盎司", "fluid ounce", "fluid ounces"},
    {U"gal", "加仑", "gallon", "gallons"}, {U"qt", "夸脱", "quart", "quarts"}, {U"pt", "品脱", "pint", "pints"},
    {U"cup", "杯", "cup", "cups"}, {U"cups", "杯", "cup", "cups"},
    {U"tsp", "茶匙", "teaspoon", "teaspoons"}, {U"tbsp", "汤匙", "tablespoon", "tablespoons"},
    // Time, speed and temperature
    {U"ns", "纳秒", "nanosecond", "nanoseconds"}, {U"µs", "微秒", "microsecond", "microseconds"},
    {U"us", "微秒", "microsecond", "microseconds", true}, {U"ms", "毫秒", "millisecond", "milliseconds"},
    {U"s", "秒", "second", "seconds"}, {U"sec", "秒", "second", "seconds"}, {U"secs", "秒", "second", "seconds"},
    {U"min", "分钟", "minute", "minutes"}, {U"mins", "分钟", "minute", "minutes"},
    {U"h", "小时", "hour", "hours"}, {U"hr", "小时", "hour", "hours"}, {U"hrs", "小时", "hour", "hours"},
    {U"d", "天", "day", "days"}, {U"wk", "周", "week", "weeks"}, {U"wks", "周", "week", "weeks"},
    {U"km/h", "公里每小时", "kilometer per hour", "kilometers per hour"}, {U"kph", "公里每小时", "kilometer per hour", "kilometers per hour"},
    {U"mph", "英里每小时", "mile per hour", "miles per hour"}, {U"m/s", "米每秒", "meter per second", "meters per second"},
    {U"cm/s", "厘米每秒", "centimeter per second", "centimeters per second"}, {U"kn", "节", "knot", "knots"},
    {U"m/s²", "米每二次方秒", "meter per second squared", "meters per second squared"},
    {U"m/s2", "米每二次方秒", "meter per second squared", "meters per second squared"},
    {U"rpm", "转每分钟", "revolution per minute", "revolutions per minute"},
    {U"°c", "摄氏度", "degree Celsius", "degrees Celsius"}, {U"℃", "摄氏度", "degree Celsius", "degrees Celsius"},
    {U"°f", "华氏度", "degree Fahrenheit", "degrees Fahrenheit"}, {U"℉", "华氏度", "degree Fahrenheit", "degrees Fahrenheit"},
    {U"K", "开尔文", "kelvin", "kelvins"},
    {U"°", "度", "degree", "degrees"},
    // Home appliances, charging and electrical measurements
    {U"pV", "皮伏", "picovolt", "picovolts", true}, {U"nV", "纳伏", "nanovolt", "nanovolts", true},
    {U"µV", "微伏", "microvolt", "microvolts"}, {U"mV", "毫伏", "millivolt", "millivolts", true},
    {U"MV", "兆伏", "megavolt", "megavolts", true},
    {U"V", "伏", "volt", "volts"}, {U"kV", "千伏", "kilovolt", "kilovolts"},
    {U"pA", "皮安", "picoamp", "picoamps", true}, {U"nA", "纳安", "nanoamp", "nanoamps", true},
    {U"µA", "微安", "microamp", "microamps"}, {U"uA", "微安", "microamp", "microamps"},
    {U"mA", "毫安", "milliamp", "milliamps"}, {U"A", "安培", "amp", "amps"},
    {U"mAh", "毫安时", "milliamp hour", "milliamp hours"}, {U"Ah", "安时", "amp hour", "amp hours"},
    {U"pW", "皮瓦", "picowatt", "picowatts", true}, {U"nW", "纳瓦", "nanowatt", "nanowatts", true},
    {U"µW", "微瓦", "microwatt", "microwatts"}, {U"mW", "毫瓦", "milliwatt", "milliwatts", true},
    {U"MW", "兆瓦", "megawatt", "megawatts", true},
    {U"W", "瓦", "watt", "watts"}, {U"kW", "千瓦", "kilowatt", "kilowatts"},
    {U"mWh", "毫瓦时", "milliwatt hour", "milliwatt hours", true},
    {U"Wh", "瓦时", "watt hour", "watt hours"}, {U"kWh", "千瓦时", "kilowatt hour", "kilowatt hours"},
    {U"MWh", "兆瓦时", "megawatt hour", "megawatt hours", true},
    {U"Ω", "欧姆", "ohm", "ohms"}, {U"ohm", "欧姆", "ohm", "ohms"},
    {U"mΩ", "毫欧", "milliohm", "milliohms", true}, {U"MΩ", "兆欧", "megohm", "megohms", true},
    {U"kΩ", "千欧", "kilohm", "kilohms"}, {U"pF", "皮法", "picofarad", "picofarads"},
    {U"nF", "纳法", "nanofarad", "nanofarads"}, {U"µF", "微法", "microfarad", "microfarads"},
    {U"uF", "微法", "microfarad", "microfarads"},
    {U"lm", "流明", "lumen", "lumens"}, {U"lx", "勒克斯", "lux", "lux"}, {U"lux", "勒克斯", "lux", "lux"},
    {U"Hz", "赫兹", "hertz", "hertz"}, {U"kHz", "千赫兹", "kilohertz", "kilohertz"},
    {U"mHz", "毫赫兹", "millihertz", "millihertz", true},
    {U"MHz", "兆赫兹", "megahertz", "megahertz"}, {U"GHz", "吉赫兹", "gigahertz", "gigahertz"},
    {U"THz", "太赫兹", "terahertz", "terahertz"},
    // Pressure, health, food energy, concentration and sound
    {U"Pa", "帕", "pascal", "pascals", true}, {U"hPa", "百帕", "hectopascal", "hectopascals"},
    {U"kPa", "千帕", "kilopascal", "kilopascals"}, {U"MPa", "兆帕", "megapascal", "megapascals", true},
    {U"bar", "巴", "bar", "bar"}, {U"mbar", "毫巴", "millibar", "millibars"},
    {U"psi", "磅每平方英寸", "pound per square inch", "pounds per square inch"},
    {U"mmHg", "毫米汞柱", "millimeter of mercury", "millimeters of mercury"},
    {U"bpm", "次每分钟", "beat per minute", "beats per minute"}, {U"dB", "分贝", "decibel", "decibels"},
    {U"ppm", "百万分率", "part per million", "parts per million"}, {U"ppb", "十亿分率", "part per billion", "parts per billion"},
    {U"mg/dL", "毫克每分升", "milligram per deciliter", "milligrams per deciliter"},
    {U"IU", "国际单位", "international unit", "international units"}, {U"IU/L", "国际单位每升", "international unit per liter", "international units per liter"},
    {U"mmol/L", "毫摩尔每升", "millimole per liter", "millimoles per liter"},
    {U"g/L", "克每升", "gram per liter", "grams per liter"}, {U"mg/L", "毫克每升", "milligram per liter", "milligrams per liter"},
    {U"µg/m³", "微克每立方米", "microgram per cubic meter", "micrograms per cubic meter"},
    {U"ug/m3", "微克每立方米", "microgram per cubic meter", "micrograms per cubic meter"},
    {U"mol", "摩尔", "mole", "moles"}, {U"mmol", "毫摩尔", "millimole", "millimoles"},
    {U"µmol", "微摩尔", "micromole", "micromoles"}, {U"J", "焦耳", "joule", "joules"}, {U"kJ", "千焦", "kilojoule", "kilojoules"},
    {U"cal", "卡路里", "calorie", "calories", true}, {U"Cal", "大卡", "dietary calorie", "dietary calories", true},
    {U"kcal", "大卡", "kilocalorie", "kilocalories"},
    // Consumer storage and network throughput
    {U"B", "字节", "byte", "bytes", true}, {U"KB", "千字节", "kilobyte", "kilobytes"},
    {U"MB", "兆字节", "megabyte", "megabytes"}, {U"GB", "吉字节", "gigabyte", "gigabytes"},
    {U"TB", "太字节", "terabyte", "terabytes"}, {U"Kb", "千比特", "kilobit", "kilobits", true},
    {U"Mb", "兆比特", "megabit", "megabits", true}, {U"Gb", "吉比特", "gigabit", "gigabits", true},
    {U"KiB", "千二进制字节", "kibibyte", "kibibytes"}, {U"MiB", "兆二进制字节", "mebibyte", "mebibytes"},
    {U"GiB", "吉二进制字节", "gibibyte", "gibibytes"}, {U"TiB", "太二进制字节", "tebibyte", "tebibytes"},
    {U"bps", "比特每秒", "bit per second", "bits per second"}, {U"kbps", "千比特每秒", "kilobit per second", "kilobits per second"},
    {U"Mbps", "兆比特每秒", "megabit per second", "megabits per second"}, {U"Gbps", "吉比特每秒", "gigabit per second", "gigabits per second"},
    {U"bit/s", "比特每秒", "bit per second", "bits per second"},
    {U"kbit/s", "千比特每秒", "kilobit per second", "kilobits per second"},
    {U"Mbit/s", "兆比特每秒", "megabit per second", "megabits per second"},
    {U"Gbit/s", "吉比特每秒", "gigabit per second", "gigabits per second"},
    {U"Tbit/s", "太比特每秒", "terabit per second", "terabits per second"},
    {U"kB/s", "千字节每秒", "kilobyte per second", "kilobytes per second", true}, {U"KB/s", "千字节每秒", "kilobyte per second", "kilobytes per second", true},
    {U"MB/s", "兆字节每秒", "megabyte per second", "megabytes per second", true},
    {U"GB/s", "吉字节每秒", "gigabyte per second", "gigabytes per second", true},
    {U"MBps", "兆字节每秒", "megabyte per second", "megabytes per second", true},
    {U"GBps", "吉字节每秒", "gigabyte per second", "gigabytes per second", true},
    {U"Mb/s", "兆比特每秒", "megabit per second", "megabits per second", true},
    {U"Gb/s", "吉比特每秒", "gigabit per second", "gigabits per second", true},
    {U"fps", "帧每秒", "frame per second", "frames per second"}, {U"px", "像素", "pixel", "pixels"},
};

char32_t unit_char(char32_t c, bool exact) {
    if (c == U'μ') return U'µ';
    if (c == U'Ω') return U'Ω';
    return !exact && c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c;
}

bool alpha(char32_t c) {
    const auto lower = unit_char(c, false);
    return lower >= U'a' && lower <= U'z';
}

bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }
bool blank(char32_t c) { return c == U' ' || c == U'\t' || c == U'\r' || c == 0xa0; }

bool match(std::u32string_view text, size_t at, std::u32string_view word, bool exact = false) {
    if (at > text.size() || word.size() > text.size() - at) return false;
    for (size_t i = 0; i < word.size(); ++i)
        if (unit_char(text[at + i], exact) != unit_char(word[i], exact)) return false;
    return true;
}

size_t clause_start(std::u32string_view text, size_t end) {
    size_t pos = end;
    while (pos && end - pos < 36) {
        const size_t before = pos - 1;
        const auto c = text[before];
        const bool decimal = c == U'.' && before && before + 1 < text.size() && digit(text[before - 1]) && digit(text[before + 1]);
        if (!decimal && (c == U'.' || c == U'。' || c == U'?' || c == U'!' || c == U'\n' || c == U',' || c == U'、' || c == U';')) break;
        --pos;
    }
    return pos;
}

enum class Context { none, temperature, capacitance, charge, amperage, length, duration, mass, text };

Context context_at(std::u32string_view text, size_t at, char32_t alias, size_t amount_start, size_t after_suffix) {
    struct Cue {
        std::u32string_view text;
        Context context;
        std::u32string_view aliases{};
    };
    static constexpr Cue cues[]{
        {U"温度", Context::temperature}, {U"气温", Context::temperature}, {U"水温", Context::temperature},
        {U"温控器", Context::temperature, U"cfk"}, {U"恒温器", Context::temperature, U"cfk"},
        {U"室温", Context::temperature}, {U"体温", Context::temperature}, {U"油温", Context::temperature},
        {U"色温", Context::temperature}, {U"华氏", Context::temperature}, {U"摄氏", Context::temperature},
        {U"预热", Context::temperature}, {U"加温", Context::temperature}, {U"恒温", Context::temperature},
        {U"冷却", Context::temperature}, {U"烤制设定", Context::temperature}, {U"白平衡", Context::temperature},
        {U"白光", Context::temperature}, {U"temperature", Context::temperature}, {U"celsius", Context::temperature},
        {U"fahrenheit", Context::temperature}, {U"thermostat", Context::temperature}, {U"griddle", Context::temperature},
        {U"chiller", Context::temperature}, {U"freezing", Context::temperature}, {U"very hot", Context::temperature},
        {U"neutral white", Context::temperature},
        {U"电容", Context::capacitance}, {U"容值", Context::capacitance}, {U"capacitance", Context::capacitance}, {U"capacitor", Context::capacitance},
        {U"电荷", Context::charge}, {U"静电", Context::charge}, {U"净电量", Context::charge}, {U"charge", Context::charge},
        {U"output", Context::amperage, U"a"}, {U"input", Context::amperage, U"a"},
        {U"电流", Context::amperage}, {U"供电回路", Context::amperage}, {U"供电口", Context::amperage},
        {U"接口", Context::amperage}, {U"amperage", Context::amperage}, {U"outlet", Context::amperage}, {U"current", Context::amperage},
        {U"长度", Context::length}, {U"宽度", Context::length}, {U"高度", Context::length},
        {U"深度", Context::length}, {U"筛网孔径", Context::length}, {U"水位深", Context::length}, {U"屏幕", Context::length},
        {U"远的地方", Context::length}, {U"length", Context::length}, {U"width", Context::length}, {U"height", Context::length},
        {U"depth", Context::length}, {U"distance", Context::length}, {U"size", Context::length},
        {U"倒计时", Context::duration}, {U"计时器", Context::duration}, {U"闹钟", Context::duration},
        {U"烤好", Context::duration}, {U"才响", Context::duration}, {U"再喝", Context::duration}, {U"timer", Context::duration},
        {U"simmer", Context::duration}, {U"steep", Context::duration},
        {U"重量", Context::mass}, {U"净重", Context::mass}, {U"称", Context::mass}, {U"面团", Context::mass},
        {U"砂糖", Context::mass}, {U"面粉", Context::mass}, {U"白糖", Context::mass},
        {U"ground coffee", Context::mass}, {U"weighs", Context::mass}, {U"weight", Context::mass},
        {U"登机口", Context::text}, {U"车位", Context::text}, {U"教室", Context::text}, {U"座位", Context::text},
        {U"房号", Context::text}, {U"病房", Context::text}, {U"基站", Context::text}, {U"蜂窝", Context::text},
        {U"信道", Context::text}, {U"通道编号", Context::text}, {U"assigned room", Context::text}, {U"channel", Context::text},
        {U"网络", Context::text}, {U"工位", Context::text}, {U"月薪", Context::text}, {U"工资", Context::text},
        {U"分辨率", Context::text}, {U"画质", Context::text}, {U"楼层", Context::text}, {U"gate", Context::text},
        {U"seat", Context::text}, {U"room number", Context::text}, {U"cellular", Context::text}, {U"salary", Context::text},
        {U"starting pay", Context::text}, {U"footage", Context::text}, {U"resolution", Context::text}, {U"floor", Context::text},
        {U"时长", Context::duration, U"m"}, {U"耗时", Context::duration, U"m"},
        {U"等待时间", Context::duration, U"m"}, {U"duration", Context::duration, U"m"},
        {U"wait time", Context::duration, U"m"}, {U"elapsed time", Context::duration, U"m"},
        {U"thermometer", Context::temperature, U"cfk"}, {U"室内恒定", Context::temperature, U"cf"},
        {U"mixture reach", Context::temperature, U"cf"}, {U"solution reach", Context::temperature, U"cf"},
        {U"liquid reach", Context::temperature, U"cf"}, {U"water reach", Context::temperature, U"cf"},
        {U"heated to", Context::temperature, U"cf"}, {U"cooled to", Context::temperature, U"cf"},
        {U"候机区域", Context::text, U"a"}, {U"候机区编号", Context::text, U"a"},
        {U"设备编号", Context::text, U"acfk"}, {U"设备标签", Context::text, U"acfk"},
        {U"equipment id", Context::text, U"acfk"}, {U"device id", Context::text, U"acfk"},
        {U"asset tag", Context::text, U"acfk"}, {U"serial number", Context::text, U"acfk"},
        {U"video was exported", Context::text, U"k"}, {U"video exported", Context::text, U"k"},
        {U"exported the video", Context::text, U"k"}, {U"export the video", Context::text, U"k"},
        {U"视频导出", Context::text, U"k"}, {U"导出视频", Context::text, U"k"},
    };
    for (const auto& cue : cues) {
        if (!match(text, at, cue.text)) continue;
        const size_t past = at + cue.text.size();
        if (alpha(cue.text.front()) && ((at && alpha(text[at - 1])) || (past < text.size() && alpha(text[past])))) continue;
        if (cue.text == U"称" && at && text[at - 1] == U'标') continue;
        if (!cue.aliases.empty()) {
            if (cue.aliases.find(alias) == std::u32string_view::npos) continue;
            // Scope the cue to this quantity rather than a measurement on the other side of it.
            const auto intervening = past <= amount_start ? text.substr(past, amount_start - past)
                                  : at >= after_suffix ? text.substr(after_suffix, at - after_suffix)
                                  : std::u32string_view{};
            if (std::any_of(intervening.begin(), intervening.end(), digit)) continue;
        }
        return cue.context;
    }
    return Context::none;
}

Context nearby_context(std::u32string_view text, size_t end, size_t suffix, size_t after_suffix,
                       size_t range_start) {
    const auto start = clause_start(text, end);
    const auto alias = unit_char(text[suffix], false);
    size_t amount_start = end;
    while (amount_start > start && blank(text[amount_start - 1])) --amount_start;
    while (amount_start > start) {
        const auto c = text[amount_start - 1];
        if (!digit(c) && c != U'.' && c != U',') break;
        --amount_start;
    }
    amount_start = std::min(amount_start, range_start);
    for (size_t pos = end; pos > start;) {
        const auto context = context_at(text, --pos, alias, amount_start, after_suffix);
        if (context != Context::none) return context;
    }
    for (size_t pos = after_suffix; pos < text.size() && pos - after_suffix < 14; ++pos) {
        const auto c = text[pos];
        if (c == U'.' || c == U'。' || c == U',' || c == U';' || c == U'?' || c == U'!' || c == U'\n') break;
        const auto context = context_at(text, pos, alias, amount_start, after_suffix);
        if (context != Context::none) return context;
    }
    return Context::none;
}

bool starts_word(std::u32string_view text, size_t at, std::u32string_view word) {
    return match(text, at, word) && (at + word.size() == text.size() || !alpha(text[at + word.size()]));
}

size_t skip_unit_space(std::u32string_view text, size_t at) {
    while (at < text.size() && blank(text[at])) ++at;
    return at;
}

size_t trim_unit_space(std::u32string_view text, size_t at) {
    while (at && blank(text[at - 1])) --at;
    return at;
}

size_t component_start(std::u32string_view text, size_t end) {
    auto start = end;
    while (start && digit(text[start - 1])) --start;
    if (start < end && start && text[start - 1] == U'.') {
        --start;
        while (start && digit(text[start - 1])) --start;
    }
    return start;
}

bool list_mark(char32_t c) { return c == U',' || c == U'、'; }

struct DurationComponent {
    size_t start = std::u32string_view::npos;
    bool listed = false;
};

DurationComponent preceding_duration_component(std::u32string_view text, size_t at) {
    auto end = trim_unit_space(text, at);
    bool listed = false;
    for (const std::u32string_view conjunction : {U"and", U"和", U"及", U"又"}) {
        if (end < conjunction.size()) continue;
        const auto start = end - conjunction.size();
        if ((start && alpha(text[start - 1]) && alpha(conjunction.front())) || !match(text, start, conjunction)) continue;
        end = trim_unit_space(text, start);
        listed = true;
        break;
    }
    if (end && list_mark(text[end - 1])) {
        end = trim_unit_space(text, end - 1);
        listed = true;
    }
    for (const std::u32string_view unit : {U"h", U"hr", U"hrs", U"hour", U"hours", U"d", U"day", U"days",
                                         U"wk", U"wks", U"week", U"weeks", U"小时", U"钟头", U"天", U"周"}) {
        if (end < unit.size() || !match(text, end - unit.size(), unit, unit.size() == 1)) continue;
        const auto number_end = trim_unit_space(text, end - unit.size());
        const auto start = component_start(text, number_end);
        if (start == number_end || number_end - start > 12) continue;
        // A preceding attached letter is valid only after a numeric time component, as in 2d4h.
        if (start && alpha(text[start - 1]) &&
            (start < 2 || !digit(text[start - 2]) || (text[start - 1] != U'h' && text[start - 1] != U'd'))) continue;
        return {start, listed};
    }
    return {};
}

DurationComponent following_duration_component(std::u32string_view text, size_t at) {
    auto start = skip_unit_space(text, at);
    bool listed = start < text.size() && list_mark(text[start]);
    if (listed) start = skip_unit_space(text, start + 1);
    for (const std::u32string_view conjunction : {U"and", U"和", U"及", U"又"}) {
        if (!starts_word(text, start, conjunction)) continue;
        start = skip_unit_space(text, start + conjunction.size());
        listed = true;
        break;
    }
    auto end = start;
    while (end < text.size() && digit(text[end])) ++end;
    if (end == start || end - start > 12) return {};
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        while (end < text.size() && digit(text[end])) ++end;
    }
    const auto suffix = skip_unit_space(text, end);
    for (const std::u32string_view unit : {U"ms", U"s", U"sec", U"secs", U"second", U"seconds", U"秒钟", U"秒"}) {
        const auto tail = suffix + unit.size();
        if (!match(text, suffix, unit, unit == U"ms" || unit == U"s") ||
            (tail < text.size() && alpha(text[tail]))) continue;
        if (tail < text.size() && std::u32string_view(U"/^²³").find(text[tail]) != std::u32string_view::npos) continue;
        return {start, listed};
    }
    return {};
}

bool duration_introduction(std::u32string_view text, size_t start, size_t after) {
    const auto first = clause_start(text, start);
    for (auto at = start; at > first;) {
        --at;
        if (context_at(text, at, U'm', start, after) == Context::duration) return true;
        if (at && alpha(text[at - 1])) continue;
        for (const auto cue : {U"takes", U"took", U"elapsed", U"runtime", U"lasted", U"waited", U"wait",
                               U"耗时", U"用时", U"持续", U"历时", U"运行"}) {
            if (starts_word(text, at, cue)) return true;
        }
    }
    return false;
}

bool length_object(std::u32string_view text, size_t at) {
    if (starts_word(text, at, U"of")) at = skip_unit_space(text, at + 2);
    for (const auto noun : {U"cable", U"cord", U"rope", U"rail", U"beam", U"tape", U"线缆", U"绳", U"长"}) {
        if (starts_word(text, at, noun)) return true;
    }
    return false;
}

bool compound_duration(std::u32string_view text, size_t number_end, size_t suffix, size_t range_start) {
    if (text[suffix] != U'm' || number_end == 0) return false;
    const auto start = component_start(text, number_end);
    if (start == number_end) return false;
    const auto after = suffix + 1;
    const auto following = skip_unit_space(text, after);
    if (following < text.size() && std::u32string_view(U"/^²³").find(text[following]) != std::u32string_view::npos)
        return false;
    const auto left = preceding_duration_component(text, std::min(start, range_start));
    const auto right = following_duration_component(text, after);
    const auto present = [](DurationComponent component) { return component.start != std::u32string_view::npos; };
    if ((present(left) && !left.listed) || (present(right) && !right.listed) ||
        (present(left) && present(right))) return true;
    if (present(left) && present(preceding_duration_component(text, left.start))) return true;
    return (present(left) || present(right)) && duration_introduction(text, present(left) ? left.start : start, after);
}

bool elapsed_to_complete(std::u32string_view text, size_t number_end, size_t suffix) {
    if (text[suffix] != U'm') return false;
    const auto start = component_start(text, number_end);
    const auto before = trim_unit_space(text, start);
    // Direct requests for a delay also apply to a single time component.
    // Length objects such as "13m of cable" have already taken precedence.
    for (std::u32string_view phrase : {U"wait", U"wait for", U"waited", U"waited for", U"lasted",
                                      U"等待", U"等待了", U"延迟", U"延迟了", U"持续", U"持续了"}) {
        if (before < phrase.size()) continue;
        const auto pos = before - phrase.size();
        if (alpha(phrase.front()) && pos && alpha(text[pos - 1])) continue;
        if (match(text, pos, phrase)) return true;
    }
    constexpr std::u32string_view cue = U"it took";
    if (before < cue.size() || !match(text, before - cue.size(), cue) ||
        (before > cue.size() && alpha(text[before - cue.size() - 1]))) return false;
    const auto next = skip_unit_space(text, suffix + 1);
    for (const auto verb : {U"to finish", U"to complete", U"to render", U"to compile", U"to load",
                            U"to install", U"to process", U"to restart"}) {
        if (starts_word(text, next, verb)) return true;
    }
    return false;
}

bool conversion_length(std::u32string_view text, size_t at) {
    for (const std::u32string_view word : {U"millimeters", U"millimetres", U"centimeters", U"centimetres",
                                         U"meters", U"metres", U"feet", U"yards", U"inches",
                                         U"mm", U"cm", U"ft"}) {
        if (starts_word(text, at, word)) return true;
    }
    return false;
}

bool preposition(std::u32string_view text, size_t at) {
    if (conversion_length(text, at)) return true;
    // A target representation after a value ("express ... in decimal
    // form") must stay outside the unit, even when the source is a length.
    for (const std::u32string_view phrase : {U"lowest terms", U"simplest terms", U"simplest form",
                                            U"reduced form", U"decimal form", U"fractional form",
                                            U"scientific notation", U"mathematical notation", U"standard form", U"binary",
                                            U"hexadecimal", U"percent", U"mathematics", U"math", U"maths",
                                            U"arithmetic", U"algebra", U"geometry", U"calculus"}) {
        if (starts_word(text, at, phrase)) return true;
    }
    for (const auto word : {std::u32string_view(U"the"), std::u32string_view(U"a"), std::u32string_view(U"an"),
                            std::u32string_view(U"my"), std::u32string_view(U"this"), std::u32string_view(U"that"),
                            std::u32string_view(U"your"), std::u32string_view(U"our"),
                            std::u32string_view(U"their"), std::u32string_view(U"his"), std::u32string_view(U"its"),
                            std::u32string_view(U"stock"), std::u32string_view(U"total"), std::u32string_view(U"transit"),
                            std::u32string_view(U"it"), std::u32string_view(U"him"), std::u32string_view(U"her"),
                            std::u32string_view(U"them"), std::u32string_view(U"us"), std::u32string_view(U"you"),
                            std::u32string_view(U"all"), std::u32string_view(U"less time"),
                            std::u32string_view(U"less than"), std::u32string_view(U"defence of"), std::u32string_view(U"defense of"),
                            std::u32string_view(U"support of")}) {
        if (starts_word(text, at, word)) return true;
    }
    return false;
}

bool valid_boundary(std::u32string_view text, size_t after) {
    return after == text.size() || !alpha(text[after]);
}

template <class Char>
UnitPeriod classify_unit_period(std::basic_string_view<Char> text, size_t period) {
    auto token = period;
    while (token && period - token < 5 && alpha(text[token - 1])) --token;
    if (token == period || (token && alpha(text[token - 1]))) return UnitPeriod::sentence;
    auto end_of_amount = token;
    while (end_of_amount && blank(text[end_of_amount - 1])) --end_of_amount;
    const auto word_is = [&](size_t from, size_t to, std::string_view word) {
        if (to - from != word.size()) return false;
        for (size_t i = 0; i < word.size(); ++i) {
            if (unit_char(text[from + i], false) != static_cast<unsigned char>(word[i])) return false;
        }
        return true;
    };
    const auto named_unit = [&](size_t from, size_t to) {
        for (std::string_view name : {"lb", "lbs", "oz", "ft", "in", "yd", "mi", "gal", "qt", "pt",
                                     "tsp", "tbsp", "hr", "hrs", "min", "mins", "sec", "secs"}) {
            if (word_is(from, to, name)) return true;
        }
        return false;
    };
    const bool percent = word_is(token, period, "cent");
    if (percent) {
        if (end_of_amount == token || end_of_amount < 3 ||
            !word_is(end_of_amount - 3, end_of_amount, "per")) return UnitPeriod::sentence;
        end_of_amount -= 3;
        if (!end_of_amount || !blank(text[end_of_amount - 1])) return UnitPeriod::sentence;
        while (end_of_amount && blank(text[end_of_amount - 1])) --end_of_amount;
    } else if (end_of_amount && text[end_of_amount - 1] == '-') --end_of_amount;
    if (!end_of_amount || !digit(text[end_of_amount - 1]) || (!percent && !named_unit(token, period)))
        return UnitPeriod::sentence;

    auto next = period + 1;
    while (next < text.size() && (text[next] == '*' || text[next] == '_' || text[next] == '~')) ++next;
    while (next < text.size() && blank(text[next])) ++next;
    if (next == text.size()) return UnitPeriod::needs_lookahead;
    if (text[next] == ',' || text[next] == ';' || text[next] == ':') return UnitPeriod::continuation;
    if (word_is(token, period, "in")) {
        auto word_end = next;
        while (word_end < text.size() && alpha(text[word_end])) ++word_end;
        for (std::string_view cue : {"tall", "wide", "long", "deep", "thick", "high"}) {
            if (word_is(next, word_end, cue)) return UnitPeriod::continuation;
        }
        return UnitPeriod::sentence;
    }
    if (text[next] >= 'a' && text[next] <= 'z') return UnitPeriod::continuation;
    if (!percent && digit(text[next])) {
        while (next < text.size() && digit(text[next])) ++next;
        if (next + 1 < text.size() && text[next] == '.' && digit(text[next + 1])) {
            ++next;
            while (next < text.size() && digit(text[next])) ++next;
        }
        while (next < text.size() && blank(text[next])) ++next;
        auto unit_end = next;
        while (unit_end < text.size() && alpha(text[unit_end])) ++unit_end;
        if (unit_end == text.size()) return UnitPeriod::needs_lookahead;
        if (text[unit_end] == '.' && named_unit(next, unit_end)) return UnitPeriod::continuation;
    }
    return UnitPeriod::sentence;
}

}  // namespace

UnitPeriod unit_period(std::string_view text, size_t period) {
    return classify_unit_period(text, period);
}

UnitPeriod unit_period(std::u32string_view text, size_t period) {
    return classify_unit_period(text, period);
}

const UnitName* measurement_unit(std::u32string_view text, size_t number_end, size_t suffix, size_t range_start,
                                 ScaleIntent scale) {
    if (suffix >= text.size()) return nullptr;
    // A dotted initialism such as c.p. is a token, not a one-letter unit.
    if (suffix + 3 < text.size() && alpha(text[suffix]) && text[suffix + 1] == U'.' &&
        alpha(text[suffix + 2]) && text[suffix + 3] == U'.') return nullptr;
    const auto intent_for = [&](size_t width, float margin = 1.f) {
        const bool fraction = range_start < number_end && number_end - range_start <= 32 &&
            text.substr(range_start, number_end - range_start).find(U'/') != text.npos;
        return classify_unit(text, number_end, suffix, width, margin, fraction ? range_start : text.npos);
    };
    const UnitName* best = nullptr;
    for (const auto& unit : units) {
        if (best && (unit.suffix.size() < best->suffix.size() ||
            (unit.suffix.size() == best->suffix.size() && best->case_sensitive))) continue;
        if (!match(text, suffix, unit.suffix, unit.case_sensitive)) continue;
        const auto after = suffix + unit.suffix.size();
        if (!valid_boundary(text, after)) continue;
        // An article, a mobile generation name and an English preposition are frequent collisions.
        if (unit.suffix == U"A" && suffix > number_end && text[suffix] == U'a') continue;
        if (unit.suffix == U"in" && suffix > number_end) {
            auto following = after;
            while (following < text.size() && blank(text[following])) ++following;
            // A count followed by "in" and another count is usually a probability.
            if (following > after && following < text.size() && digit(text[following]) &&
                nearby_context(text, number_end, suffix, after, range_start) != Context::length) continue;
            if (following < text.size() && alpha(text[following])) {
                if (preposition(text, following)) continue;
                // In "8 in to centimeters" the source is an inch unit.
                const auto link = starts_word(text, following, U"to") ? 2u :
                                  starts_word(text, following, U"into") ? 4u : 0u;
                const bool conversion = link && conversion_length(text, skip_unit_space(text, following + link));
                auto start = number_end;
                while (start && digit(text[start - 1])) --start;
                const bool possible_year = number_end - start == 4 && (text[start] == U'1' || text[start] == U'2');
                const auto context = nearby_context(text, number_end, suffix, after, range_start);
                const bool extent = starts_word(text, following, U"long") || starts_word(text, following, U"wide") ||
                    starts_word(text, following, U"tall") || starts_word(text, following, U"deep");
                if (!extent && context != Context::length && !conversion) {
                    auto before = start;
                    while (before && blank(text[before - 1])) --before;
                    auto word = before;
                    while (word && alpha(text[word - 1])) --word;
                    const bool article = starts_word(text, word, U"a") || starts_word(text, word, U"an") ||
                                         starts_word(text, word, U"the");
                    // Case is lost in the hashed context. Preserve place and month
                    // names after counts but allow modifiers like "a 24 in Monitor".
                    if (following > after && text[following] >= U'A' && text[following] <= U'Z' &&
                        (possible_year || (before && !article && text[suffix] == U'i'))) continue;
                    // Keep the determiner and head noun together without unrelated
                    // earlier verbs competing for the same hashed features.
                    const auto intent = article ?
                        classify_unit(text.substr(word), number_end - word, suffix - word, 2) : intent_for(2);
                    if (intent != UnitIntent::unit) continue;
                }
            }
        }
        best = &unit;
    }
    if (best) {
        if (best->suffix == U"A") {
            auto start = number_end;
            while (start && digit(text[start - 1])) --start;
            if (text[suffix] == U'A' && infer_amperage(text, start, suffix + 1)) return best;
            const auto context = nearby_context(text, number_end, suffix, suffix + 1, range_start);
            if (context == Context::text || (context != Context::amperage
                && intent_for(1) == UnitIntent::text)) return nullptr;
        }
        if (best->suffix == U"g" && text[suffix] == U'G') {
            const auto context = nearby_context(text, number_end, suffix, suffix + 1, range_start);
            if (context == Context::text || (context != Context::mass
                && intent_for(1) != UnitIntent::unit)) return nullptr;
        }
        if (best->suffix == U"m" || best->suffix == U"m2" || best->suffix == U"m3") {
            const auto context = nearby_context(text, number_end, suffix, suffix + 1, range_start);
            static constexpr UnitName minute{U"m", "分钟", "minute", "minutes"};
            if (best->suffix == U"m") {
                if (length_object(text, skip_unit_space(text, suffix + 1))) return best;
                if (context == Context::duration || (context == Context::none
                    && (compound_duration(text, number_end, suffix, range_start) ||
                        elapsed_to_complete(text, number_end, suffix) ||
                        scale == ScaleIntent::duration ||
                        ((text[suffix] != U'M' || scale != ScaleIntent::physical) &&
                         intent_for(1, 1.8f) == UnitIntent::duration)))) return &minute;
            } else if (text[suffix] == U'm' && context != Context::length &&
                       following_duration_component(text, suffix + 1).start == suffix + 1) {
                // A complete seconds field after m takes priority over a
                // partial m2 or m3 unit, including a standalone 1m20s.
                if (suffix + 2 < text.size() && digit(text[suffix + 2])) return &minute;
                const auto start = std::min(component_start(text, number_end), range_start);
                if (context == Context::duration || duration_introduction(text, start, suffix + 1) ||
                    preceding_duration_component(text, start).start != std::u32string_view::npos) return &minute;
            }
        }
        return best;
    }
    if (!valid_boundary(text, suffix + 1)) return nullptr;
    const auto symbol = unit_char(text[suffix], false);
    if (symbol != U'f' && symbol != U'c' && text[suffix] != U'K') return nullptr;
    const auto context = nearby_context(text, number_end, suffix, suffix + 1, range_start);
    const auto intent = context == Context::none ? intent_for(1) : UnitIntent::unknown;
    if (symbol == U'f' && (context == Context::capacitance || intent == UnitIntent::capacitance)) {
        static constexpr UnitName farad{U"F", "法拉", "farad", "farads"};
        return &farad;
    }
    if (symbol == U'c' && (context == Context::charge || intent == UnitIntent::charge)) {
        static constexpr UnitName coulomb{U"C", "库仑", "coulomb", "coulombs"};
        return &coulomb;
    }
    if (context != Context::temperature && intent != UnitIntent::temperature) return nullptr;
    static constexpr UnitName fahrenheit{U"F", "华氏度", "degree Fahrenheit", "degrees Fahrenheit"};
    static constexpr UnitName celsius{U"C", "摄氏度", "degree Celsius", "degrees Celsius"};
    static constexpr UnitName kelvin{U"K", "开尔文", "kelvin", "kelvins"};
    return symbol == U'f' ? &fahrenheit : symbol == U'c' ? &celsius : &kelvin;
}

bool spelled_english_unit(std::u32string_view text, size_t at) {
    if (at >= text.size() || !alpha(text[at]) || unit_char(text[at], false) != text[at]) return false;
    for (const auto name : {U"ton", U"tons", U"tonne", U"tonnes", U"fathom", U"fathoms",
                            U"square inch", U"square inches", U"square yard", U"square yards",
                            U"square mile", U"square miles", U"cubic inch", U"cubic inches",
                            U"cubic yard", U"cubic yards"})
        if (starts_word(text, at, name)) return true;
    for (const auto& unit : units) {
        for (const std::string_view name : {unit.singular, unit.plural}) {
            if (name.empty() || name.size() > text.size() - at || static_cast<unsigned char>(name.front()) != text[at]) continue;
            const auto after = at + name.size();
            if ((after == text.size() || !alpha(text[after])) &&
                std::equal(name.begin(), name.end(), text.begin() + at,
                           [](unsigned char a, char32_t b) { return unit_char(a, false) == unit_char(b, false); }))
                return true;
        }
    }
    return false;
}

std::u32string_view expanded_unit_character(char32_t scalar) {
    if (scalar < 0x2100 || (scalar >= 0x2150 && scalar < 0x3300) || (scalar >= 0x3400 && scalar != 0xfe6a)) return {};
    static constexpr std::pair<char32_t, std::u32string_view> mappings[]{
#include "unicode_units.inc"
    };
    const auto entry = std::lower_bound(std::begin(mappings), std::end(mappings), scalar,
                                        [](const auto& row, char32_t code) { return row.first < code; });
    return entry != std::end(mappings) && entry->first == scalar ? entry->second : std::u32string_view{};
}

bool native_unit_suffix(std::u32string_view text, size_t at) {
    constexpr std::u32string_view names[]{U"个", U"台", U"套", U"件", U"秒", U"分钟", U"小时", U"天", U"月", U"年", U"周", U"倍", U"项", U"伏",
        U"米", U"厘米", U"毫米", U"公里", U"千米", U"英尺", U"英寸", U"英里", U"海里", U"平方米", U"立方米", U"亩", U"公顷", U"克", U"公斤",
        U"千克", U"毫克", U"斤", U"市斤", U"两", U"吨", U"磅", U"盎司", U"升", U"毫升", U"加仑", U"杯", U"茶匙", U"汤匙", U"摄氏度", U"华氏度",
        U"度", U"瓦", U"千瓦时", U"千瓦", U"毫安时", U"安培", U"欧姆", U"次", U"批", U"页", U"位", U"只", U"盒", U"瓶", U"片", U"粒",
        U"幢", U"栋", U"棟", U"层", U"層", U"%", U"‰"};
    for (const auto name : names) if (match(text, at, name)) return true;
    return false;
}

}  // namespace spx_g2p
