#include "speech_frontend.h"
#include "english_frontend.h"
#include "text_normalizer.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <tuple>

namespace {

std::string normalized(std::string_view raw, spx_g2p::TextLocale locale = spx_g2p::TextLocale::automatic) {
    std::string result;
    for (const auto& unit : spx_g2p::normalize_text(raw, locale)) {
        if (unit.kind == spx_g2p::TextKind::silent_punctuation ||
            unit.kind == spx_g2p::TextKind::continuation) continue;
        if (!result.empty()) result += '|';
        result += unit.text;
    }
    return result;
}

void check(std::string_view text, std::string_view expected) {
    const auto actual = normalized(text);
    if (actual != expected) {
        std::cerr << text << "\nexpected " << expected << "\nactual   " << actual << '\n';
        std::abort();
    }
}

bool has_marker(const std::vector<spx_tts::TextClause>& clauses, unsigned marker) {
    for (const auto& clause : clauses)
        if (std::find(clause.phones.ids.begin(), clause.phones.ids.end(), marker) != clause.phones.ids.end()) return true;
    return false;
}

std::string read_asset(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void require(bool condition, const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    const std::filesystem::path assets(argv[1]);
    const auto table = read_asset(assets / "speech/phones.txt");
    const auto dictionary = read_asset(argc == 3 ? std::filesystem::path(argv[2]) :
                                       assets / "speech/english_lexicon.bin");
    const auto network = read_asset(assets / "speech/english_nn.bin");
    spx_tts::Frontend frontend(table, dictionary, network, (assets / "model.bin").string(), (assets / "lexicon.bin").string());
    // The board loads the table from a bounded flash view, without iostreams.
    const auto tiny_table = [&](std::string_view data) {
        spx_tts::Frontend probe(data, dictionary, network, (assets / "model.bin").string(),
                                        (assets / "lexicon.bin").string());
    };
    const std::string markers = "1 2 405 3 6 5 7 8\r\n000 406\r\n";
    tiny_table(markers + "\r\na\t129 : 1\t33:0");
    for (auto bad : {"a 407:0", "a 129:2", "a 129:", "a 129:\n1 33:0", "a 4294967296:0", "a 22,1"}) {
        bool rejected = false;
        try { tiny_table(markers + bad); }
        catch (const std::runtime_error&) { rejected = true; }
        require(rejected, "malformed phone table accepted");
    }
    check("The fraction is 17 / 25.", "The|fraction|is|seventeen|twenty|fifths|.");
    check("The fraction is 1 / 2 kg.", "The|fraction|is|one|half|kilogram|.");
    check("4 1/2 lbs", "four|and|a|half|pounds");
    check("3/4 cup of sugar", "three|quarters|of|a|cup|of|sugar");
    check("1/2 kg 和 3/4 kg", "二分之一千克和四分之三千克");
    check("温度 -3 1/2°C。", "温度负三又二分之一摄氏度|.");
    check("等待2 1/2 m。", "等待二又二分之一分钟|.");
    check("Cut 4 1/8 inches.", "Cut|four|and|an|eighth|inches|.");
    check("23 4/5th", "twenty|three|and|four|fifths");
    check("编号 12/34。", "编号一二斜杠三四|.");
    check("Smith 1984, pp. 15-18.", "Smith|nineteen|eighty|four|,|P|P|fifteen|to|eighteen|.");
    check("The 1996 Summer Olympics.", "The|nineteen|ninety|six|Summer|Olympics|.");
    check("The period runs from 1988 to 1992.", "The|period|runs|from|nineteen|eighty|eight|to|nineteen|ninety|two|.");
    check("The signal has 1/f noise.", "The|signal|has|one|per|F|noise|.");
    check("Model 1/f-4s.", "Model|one|slash|F|four|S|.");
    check("The model number is 1/f-4s.", "The|model|number|is|one|slash|F|four|S|.");
    check("型号1/f-4s。", "型号一斜杠|F|四|S|.");
    check("他在98年5月3日出生。", "他在九八年五月三日出生|.");
    check("今天是 2026 年 12 月 28 日，您的订单金额是 128.50 元。", "今天是二零二六年十二月二十八日|,|您的订单金额是一百二十八元五角|.");
    check("日期为 2000 年 02 月 29 日。", "日期为二零零零年二月二十九日|.");
    check("他在 98 年 05 月 03 日出生。", "他在九八年五月三日出生|.");
    check("任期从 20 年到 25 年。", "任期从二十年到二十五年|.");
    check("2026-01-08 08:05:03", "二零二六年一月八日八点零五分三秒");
    check("2026/01/08 08:05", "二零二六年一月八日八点零五分");
    check("下午 1 点 01 分。", "下午一点零一分|.");
    check("我们在这里住了1000年。", "我们在这里住了一千年|.");
    check("50年", "五十年");
    check("二〇〇八年。", "二零零八年|.");
    check("一九○○年。", "一九零零年|.");
    check("○ 普通条目。", "普通条目|.");
    check("他一漂就是50年。", "他一漂就是五十年|.");
    check("他读书的那一年就是50年。", "他读书的那一年就是五零年|.");
    check("我出生在90年。", "我出生在九零年|.");
    check("照片拍摄于96年。", "照片拍摄于九六年|.");
    check("从98年到99年。", "从九八年到九九年|.");
    check("任期从20年到25年。", "任期从二十年到二十五年|.");
    check("贷款期限是25年。", "贷款期限是二十五年|.");
    check("50年时长。", "五十年时长|.");
    check("上世纪90年代。", "上世纪九十年代|.");
    check("这件事发生在50年。", "这件事发生在五零年|.");
    check("In 2012 the district changed.", "In|twenty|twelve|the|district|changed|.");
    check("They lived in 1825 homes.", "They|lived|in|one|thousand|eight|hundred|twenty|five|homes|.");
    check("花了50年建成。", "花了五十年建成|.");
    check("银行卡尾号1702，手机尾号1702。", "银行卡尾号一七零二|,|手机尾号幺七零二|.");
    check("中国、日本和德国。", "中国|,|日本和德国|.");
    require(spx_g2p::normalized_text(spx_g2p::normalize_text("北京、上海")) == "北京、上海", "enumeration comma");
    check("6-3000", "六到三千");
    check("1-5000", "一到五千");
    check("2006 World Cup.", "two|thousand|six|World|Cup|.");
    check("2022 Winter Olympics.", "twenty|twenty|two|Winter|Olympics|.");
    check("1-2024", "二零二四年一月");
    check("1-8090", "一横线八零九零");
    check("Compute 978-0.", "Compute|nine|hundred|seventy|eight|minus|zero|.");
    require(normalized("979-1", spx_g2p::TextLocale::english) == "nine|hundred|and|seventy|nine|dash|one", "ISBN prefix");
    require(normalized("123.", spx_g2p::TextLocale::english) == "one|hundred|twenty|three|.", "isolated integer");
    require(normalized("$145-$205", spx_g2p::TextLocale::english) ==
            "one|hundred|and|forty|five|dollars|to|two|hundred|and|five|dollars", "standalone prices");
    check("1/f-4s", "one|slash|F|four|S");
    check("组队1-2", "组队一到二");
    check("拉齐奥 2/2", "拉齐奥二比二");
    check("The HTML tag <p> defines a paragraph.", "The|HTML|tag|p|defines|a|paragraph|.");
    check("São João and São João.", "Sao|Joao|and|Sao|Joao|.");
    check("长度为5Å。", "长度为五埃|.");
    check("Length: 1 Å.", "Length|,|one|angstrom|.");
    check("The size is 5 µm.", "The|size|is|five|micrometers|.");
    check("The publisher lists ISBN 978-0-306-40615-7.",
          "The|publisher|lists|I|S|B|N|nine|seven|eight|zero|three|zero|six|four|zero|six|one|five|seven|.");
    check("The label is 1/N-27d.", "The|label|is|one|slash|N|two|seven|D|.");
    check("The PDF and PDFs.", "The|P|D|F|and|PDFs|.");
    check("The report lists ƛ and ɧ.", "The|report|lists|lambda|with|stroke|and|heng|with|hook|.");
    check("Mr John vs Dr Avery.", "mister|John|versus|doctor|Avery|.");
    require(normalized("£2.01", spx_g2p::TextLocale::english) == "two|pounds|one|penny", "compact price");
    require(normalized("1991 for the Amiga CDTV", spx_g2p::TextLocale::english) == "nineteen|ninety|one|for|the|Amiga|CDTV", "platform year");
    check("Catalog. 1991 for the Amiga CDTV", "Catalog|.|nineteen|ninety|one|for|the|Amiga|CDTV");
    check("Time. 1:02:03 p.m.", "Time|.|one|hour|two|minutes|and|three|seconds|PM|.");
    check("At 9:01:02 p.m. we go.", "At|nine|oh|one|PM|and|two|seconds|we|go|.");
    check("He said \"Buy a 12\" tablet.\"", "He|said|Buy|a|twelve|inch|tablet|.");
    check("The height is 12\" and depth is 7\".", "The|height|is|twelve|inches|and|depth|is|seven|inches|.");
    check("The board is 7\" wide.", "The|board|is|seven|inches|wide|.");
    check("A 7\" tablet.", "A|seven|inch|tablet|.");
    check("Use a 3/4\" pipe.", "Use|a|three|quarter|inch|pipe|.");
    check("A 3\" x 5\" frame.", "A|three|inch|by|five|inch|frame|.");
    check("The screen says \"12\".", "The|screen|says|twelve|.");
    check("The PIN is \"12\".", "The|PIN|is|one|two|.");
    check("The sign says \"width 7\".", "The|sign|says|width|seven|.");
    check("显示器尺寸为27\"。", "显示器尺寸为二十七英寸|.");
    check("The crisis of 1864 was severe.", "The|crisis|of|eighteen|sixty|four|was|severe|.");
    check("The package contains about 1864 units.",
          "The|package|contains|about|one|thousand|eight|hundred|sixty|four|units|.");
    check("Meet Samuel II.", "Meet|Samuel|the|second|.");
    check("King David IV", "King|David|the|fourth");
    check("Peter V. Lewis", "Peter|V|.|Lewis");
    check("Model II", "Model|II");
    check("Sam I am.", "Sam|I|am|.");
    check("The number is. '7", "The|number|is|.|seven");
    check("5! Good job.", "five|!|Good|job|.");
    check("Prices in $¥€.", "Prices|in|dollar|yen|euro|.");
    check("RMB symbols $¥€.", "RMB|symbols|dollar|yuan|euro|.");
    check("Dial *123*4#.", "Dial|asterisk|one|two|three|asterisk|four|hash|.");
    check("Press *#06#.", "Press|asterisk|hash|zero|six|hash|.");
    check("Enter **2*8** on the keypad.", "Enter|two|asterisk|eight|on|the|keypad|.");
    check("Press the * key.", "Press|the|asterisk|key|.");
    check("Compute 2*8.", "Compute|two|times|eight|.");
    check("Calculate 1200/30.", "Calculate|one|thousand|two|hundred|divided|by|thirty|.");
    check("I won 2-1.", "I|won|two|to|one|.");
    check("It costs 500 won.", "It|costs|five|hundred|won|.");
    check("It costs $.01.", "It|costs|one|cent|.");
    check("It costs $.506.", "It|costs|point|five|zero|six|dollars|.");
    check("Use 3M tape.", "Use|three|M|tape|.");
    check("Use 3 m of tape.", "Use|three|meters|of|tape|.");
    check("The period 1961–1965.", "The|period|nineteen|sixty|one|to|nineteen|sixty|five|.");
    check("Please email developersupport@example.org.", "Please|email|developer|support|at|example|dot|org|.");
    check("customerhelpdesk@example.org", "customer|help|desk|at|example|dot|org");
    check("alicehelp@example.org", "alicehelp|at|example|dot|org");
    check("QR-32/008251-B", "QR|thirty|two|slash|zero|zero|eight|two|five|one|B");
    check("The reference code is 1/f-4s.", "The|reference|code|is|one|slash|F|four|S|.");
    check("Call 876.765.0.21.", "Call|eight|seven|six|dot|seven|six|five|dot|zero|dot|two|one|.");
    check("10:00:05 a.m.", "ten|hours|zero|minutes|and|five|seconds|AM|.");
    check("The shop opened in 1887 for the winter.", "The|shop|opened|in|eighteen|eighty|seven|for|the|winter|.");
    check("The novel was called \"1957\".", "The|novel|was|called|nineteen|fifty|seven|.");
    check("My PIN is \"1957\".", "My|PIN|is|one|nine|five|seven|.");
    check("There were around 1745 applications.", "There|were|around|one|thousand|seven|hundred|forty|five|applications|.");
    check("2 - 9", "二减九");
    check("Compute 300 - 57218.", "Compute|three|hundred|minus|fifty|seven|thousand|two|hundred|eighteen|.");
    check("The price is ₩5000.", "The|price|is|five|thousand|won|.");
    check("₩", "韩元符号");
    require(normalized("₩", spx_g2p::TextLocale::english) == "won|sign", "standalone won sign");
    check("[world]", "world");
    check("[HH AH0 L OW1]", "[HH AH0 L OW1]");
    check("[həˈloʊ]", "[həˈloʊ]");
    check("3/14/2026", "二零二六年三月十四日");
    check("serial number 15 / 22", "serial|number|one|five|slash|two|two");
    require(normalized("and/or", spx_g2p::TextLocale::english) == "and|slash|or", "isolated slash");
    check("Wait for 13m.", "Wait|for|thirteen|minutes|.");
    check("请等待13m。", "请等待十三分钟|.");
    check("延迟了13m。", "延迟了十三分钟|.");
    check("Wait for 13m of cable.", "Wait|for|thirteen|meters|of|cable|.");
    check("Wait for 1800s.", "Wait|for|one|thousand|eight|hundred|seconds|.");
    check("We met in the 1980s.", "We|met|in|the|nineteen|eighties|.");
    check("23:00", "二十三点整");
    check("1m20s", "一分钟二十秒");
    check("1m2", "一平方米");
    check("使用3D打印。", "使用三|D|打印|.");
    check("5G网络", "五|G|网络");
    check("设备编号 25d08A。", "设备编号二五|D|零八|A|.");
    check("The slope is Δy/Δx.", "The|slope|is|delta|y|over|delta|x|.");
    check("The ratio is 1.5:1.", "The|ratio|is|one|point|five|to|one|.");
    check("比例为1:1.5。", "比例为一比一点五|.");
    check("<noise/>hi", "hi");
    check("2 < 3 and 4 > 1.", "two|is|less|than|three|and|four|is|greater|than|one|.");
    check("The chord is **B♭m**.", "The|chord|is|B|flat|minor|.");
    check("The chord is F#.", "The|chord|is|F|sharp|.");
    check("This is an Amaj7.", "This|is|an|A|major|seventh|.");
    check("The tempo is ♩=80.", "The|tempo|is|quarter|note|equals|eighty|.");
    check("The time signature is 7/8.", "The|time|signature|is|seven|eight|.");
    check("The chord progression is I–IV–V.", "The|chord|progression|is|one|four|five|.");
    check("和弦进行I-IV-V。", "和弦进行一四五|.");
    check("B♭小调。", "降|B|小调|.");
    check("和弦C7，节奏为6/8拍。", "和弦|C|七|,|节奏为六八拍|.");
    check("速度标记♩=120。", "速度标记四分音符等于一百二十|.");
    check("Learn C# and F# here.", "Learn|C|hash|and|F|hash|here|.");
    check("The ratio is 7/8.", "The|ratio|is|seven|to|eight|.");
    check("温度是26.5°C，湿度60%，电压24V。", "温度是二十六点五摄氏度|,|湿度百分之六十|,|电压二十四伏|.");
    check("今天是2026-12-04，上午8:05。", "今天是二零二六年十二月四日|,|上午八点零五分|.");
    check("验证码是008611。", "验证码是零零八六一一|.");
    check("The price is $12.50 and the discount is 5%.",
          "The|price|is|twelve|dollars|and|fifty|cents|and|the|discount|is|five|percent|.");
    check("Our offer is $2–3bn. We paid £2 and 25p.",
          "Our|offer|is|two|billion|dollars|to|three|billion|dollars|.|We|paid|two|pounds|and|twenty|five|pence|.");
    check("The reading is 44º.", "The|reading|is|forty|four|degrees|.");
    check("Check §4. There were 114...48 remaining.",
          "Check|section|four|.|There|were|one|hundred|fourteen|.|forty|eight|remaining|.");
    check("The cost is $15 per sq. ft.", "The|cost|is|fifteen|dollars|per|square|foot|.");
    check("The part is 2x8 mm. Use a 7.2-millimeter bit.",
          "The|part|is|two|by|eight|millimeters|.|Use|a|seven|point|two|millimeter|bit|.");
    check("Fiscal growth was strongest in 3Q23.", "Fiscal|growth|was|strongest|in|the|third|quarter|of|twenty|three|.");
    check("最低温度为 - 5°C。", "最低温度为负五摄氏度|.");
    check("- 5°C 以下属于低温。", "负五摄氏度以下属于低温|.");
    check("- 5°C 冷藏。", "五摄氏度冷藏|.");
    check("输出电压为 - 12.5V。", "输出电压为负十二点五伏|.");
    check("The input voltage is - 3 V.", "The|input|voltage|is|minus|three|volts|.");
    check("按下 ! 键。", "按下感叹号键|.");
    check("请用 = 作为分隔符。", "请用等号作为分隔符|.");
    check("操作提示：请按 & 键。", "操作提示|,|请按和号键|.");
    check("请选择红色/黑色。", "请选择红色或黑色|.");
    check("请选择文件夹 docs/images。", "请选择文件夹|docs|slash|images|.");
    check("Choose tea / coffee.", "Choose|tea|or|coffee|.");
    check("Type -.5", "Type|minus|point|five");
    check("Enter −.4", "Enter|minus|point|four");
    check("请输入-.5。", "请输入负零点五|.");
    check("请输入−.4。", "请输入负零点四|.");
    check("Type — or – here.", "Type|em|dash|or|en|dash|here|.");
    check("请输入—和–。", "请输入破折号和短破折号|.");
    check("请粘贴“–”。", "请粘贴短破折号|.");
    check("请输入——。", "请输入破折号|.");
    check("这段文字—键盘。", "这段文字键盘|.");
    check("Type the ^ character.", "Type|the|caret|character|.");
    check("求商 14 / 7。", "求商十四除以七|.");
    check("The pie was divided into 1/12 slices.", "The|pie|was|divided|into|one|twelfth|slices|.");
    check("The team won in the final 6 - 4, 7 - 5.", "The|team|won|in|the|final|six|to|four|,|seven|to|five|.");
    check("Use #FoodNews for updates.", "Use|hashtag|Food|News|for|updates|.");
    check("Reply to @user_team.", "Reply|to|at|user|team|.");
    check("- 4°C 保存样品。", "四摄氏度保存样品|.");
    check("- 6°C 是今天的最低温度。", "负六摄氏度是今天的最低温度|.");
    check("Run an A/B test.", "Run|an|A|B|test|.");
    check("We offer 24/7 support.", "We|offer|twenty|four|seven|support|.");
    check("The fraction is 24/7.", "The|fraction|is|twenty|four|sevenths|.");
    check("From 2020-2024 it grew.", "From|twenty|twenty|to|twenty|twenty|four|it|grew|.");
    check("Take a walk along Pine St. today.", "Take|a|walk|along|Pine|Street|today|.");
    check("It costs approx. two dollars.", "It|costs|approximately|two|dollars|.");
    check("Mr. and Mrs. Jones arrived.", "mister|and|misses|Jones|arrived|.");
    check("The ratio of r^3 to T^2.", "The|ratio|of|r|cubed|to|T|squared|.");
    check("温度范围 -10°C ~ +10°C。", "温度范围负十摄氏度到正十摄氏度|.");
    check("Range -20°C ~ +30°C.", "Range|minus|twenty|degrees|Celsius|to|plus|thirty|degrees|Celsius|.");
    check("按下 + 或 - 键。", "按下加号或短横线键|.");
    check("2020-2024", "二零二零年到二零二四年");
    check("2020年-2024年", "二零二零年到二零二四年");
    check("2018–2021学年", "二零一八年到二零二一学年");
    check("有效期为 2020-2024。", "有效期为二零二零年到二零二四年|.");
    check("编号 2020-2024", "编号二零二零二零二四");
    check("计算 2020-2024。", "计算二千零二十减二千零二十四|.");
    check("2020-2024 kg", "二千零二十到二千零二十四千克");
    check("The COVID-19 report.", "The|covid|nineteen|report|.");
    using spx_g2p::TextLocale;
    require(normalized("2 5/3", TextLocale::english) == "two|and|five|thirds", "improper mixed fraction");
    require(normalized("4 25/1", TextLocale::english) == "four|and|twenty|five|over|one", "unit denominator");
    require(normalized("¥50", TextLocale::english) == "fifty|yen", "bare yen sign in English");
    require(normalized("US$12", TextLocale::english) == "twelve|US|dollars", "explicit US currency");
    require(normalized("08/05", TextLocale::mandarin) == "八月五日", "padded month and day");
    require(normalized("(1791-1824).", TextLocale::english) == "seventeen|ninety|one|to|eighteen|twenty|four|.",
            "English year span in parentheses");
    check("气温升至 + 5°C。", "气温升至正五摄氏度|.");
    check("请输入 // 字符。", "请输入双斜杠字符|.");
    check("请输入 \\* 字符。", "请输入星号字符|.");
    check("请复制 & 符号。", "请复制和号符号|.");
    check("请复制 . 字符。", "请复制点号字符|.");
    check("请输入 。 符号。", "请输入句号符号|.");
    check("请复制 - 字符。", "请复制短横线字符|.");
    check("请复制 + 字符。", "请复制加号字符|.");
    check("计算差值 5-2。", "计算差值五减二|.");
    check("The archive covers the 1960s–80s.", "The|archive|covers|the|nineteen|sixties|to|eighties|.");
    check("It opened in the mid-80s.", "It|opened|in|the|mid|eighties|.");
    check("The contract expires on 11/30.", "The|contract|expires|on|november|thirtieth|.");
    check("The report was filed on 8-15-2023.", "The|report|was|filed|on|august|fifteenth|twenty|twenty|three|.");
    check("The team won 7-0.", "The|team|won|seven|to|zero|.");
    check("The team won 500 won.", "The|team|won|five|hundred|won|.");
    check("The cricket score was 320-6.", "The|cricket|score|was|three|hundred|twenty|for|six|.");
    check("Add 1/2 cup of sugar.", "Add|one|half|cup|of|sugar|.");
    check("湖人队以108-105获胜。", "湖人队以一百零八比一百零五获胜|.");
    check("第3局21:19。", "第三局二十一比十九|.");
    check("总分365分。", "总分三百六十五分|.");
    check("研讨会定在3.4.", "研讨会定在三月四日|.");
    check("我的生日是3/4。", "我的生日是三月四日|.");
    check("生日蛋糕还剩1/9。", "生日蛋糕还剩九分之一|.");
    check("纪念日消费了3.4。", "纪念日消费了三点四|.");
    check("生日是3/4米。", "生日是四分之三米|.");
    check("生日是2/30。", "生日是三十分之二|.");
    check("7/4是美国独立日。", "七月四日是美国独立日|.");
    check("2023财年，每月15号发工资。", "二零二三财年|,|每月十五号发工资|.");
    check("5/6的通过率。", "六分之五的通过率|.");
    check("Revenue in the 2H 2025.", "Revenue|in|the|second|half|of|twenty|twenty|five|.");
    check("1H23", "the|first|half|of|twenty|three");
    check("Model number 3Q22.", "Model|number|three|Q|two|two|.");
    check("Open file:///photos/image.jpg.", "Open|file|colon|slash|slash|slash|photos|slash|image|dot|JPEG|.");
    const auto file_clauses = frontend.prepare("Open file:///photos/image.jpg.", true);
    require(file_clauses.size() > 1 && std::string_view(file_clauses.front().boundary) == "continuation" &&
            file_clauses.front().phones.ids.size() <= 22, "File address starts with a short usable clause");
    check("She earned a Ph.D. in physics.", "She|earned|a|PHD|in|physics|.");
    check("I use a 401(k) plan.", "I|use|a|four|oh|one|K|plan|.");
    check("See section 401(k) of the statute.", "See|section|four|hundred|one|k|of|the|statute|.");
    check("Serial number is t-0t25d12-f.", "Serial|number|is|T|zero|T|two|five|D|one|two|F|.");
    check("Part number beta-24v.", "Part|number|B|E|T|A|two|four|V|.");
    check("C. S. Lewis arrived.", "C|S|Lewis|arrived|.");
    check("Dr. Lopez lived at 615 N 2nd Ave.",
          "doctor|Lopez|lived|at|six|fifteen|North|second|Avenue|.");
    check("The OTP is xc7406.", "The|OTP|is|X|C|seven|four|zero|six|.");
    check("The balance is U.S.$38.4107bn.",
          "The|balance|is|thirty|eight|point|four|one|zero|seven|billion|dollars|.");
    using spx_g2p::normalize_text;
    using spx_g2p::normalized_text;
    require(normalized_text(normalize_text("Call me at 202-555-0199."), true) ==
            "Call me at two zero two, five five five, zero one nine nine.", "English telephone display grouping");
    require(normalized_text(normalize_text("She said: \"Keep 3 kg, please!\""), true) ==
            "She said: \"Keep three kilograms, please!\"", "Quotation and sentence punctuation");
    check("The temperature is -2.5°C.", "The|temperature|is|minus|two|point|five|degrees|Celsius|.");
    check("设备通过Wi-Fi连接到AirPods，连接速度250Mbps。", "设备通过|wifi|连接到|AirPods|,|连接速度二百五十兆比特每秒|.");
    check("固件版本为2.3.1。", "固件版本为二点三点一|.");
    check("1：1", "一比一");
    check("10：10", "十点十分");
    check("按 1 ： 1 混合，配比是10:10。", "按一比一混合|,|配比是十比十|.");
    check("比分是10：10，请在上午10:10提醒。", "比分是十比十|,|请在上午十点十分提醒|.");
    check("倒计时10:10，耗时1:02:03。", "倒计时十分十秒|,|耗时一小时二分三秒|.");
    check("现在是凌晨01:01:30。", "现在是凌晨一点一分三十秒|.");
    check("Mix at a ratio of 10:10. Start at 10:10.", "Mix|at|a|ratio|of|ten|to|ten|.|Start|at|ten|ten|.");
    check("The timer is 1:05.", "The|timer|is|one|minute|five|seconds|.");
    check("Meet at 9:05:07 a.m.", "Meet|at|nine|oh|five|AM|and|seven|seconds|.");
    check("上午9:05 a.m.复位。倒计时9:05。", "上午九点零五分复位|.|倒计时九分五秒|.");
    check("报表日期05/08，抽检配比05/08，行号05/08。",
          "报表日期五月八日|,|抽检配比五比八|,|行号零五斜杠零八|.");
    check("速度20公里/小时，密度单位kg/m³，费用50元/小时。",
          "速度二十公里每小时|,|密度单位千克每立方米|,|费用五十元每小时|.");
    check("密码是1234，电话是138-0013-8000，库存是1234台。",
          "密码是一二三四|,|电话是幺三八零零幺三八零零零|,|库存是一千二百三十四台|.");
    check("请拨打 +86 (10) 1234-5678。", "请拨打加八六幺零幺二三四五六七八|.");
    check("快递单号990102。", "快递单号九九零一零二|.");
    check("￥12.50，9.05元，¥0.06，$12.51，JPY100。",
          "十二元五角|,|九元零五分|,|六分|,|十二美元五十一美分|,|一百日元|.");
    check("余额12.50。温度12.50。电压12.50V。", "余额十二元五角|.|温度十二点五零|.|电压十二点五零伏|.");
    check("GBP 1.01 is due.", "one|pound|and|one|penny|is|due|.");
    check("校验码是００７３－１８，请按位输入。金额是1234，库存是1234件。",
          "校验码是零零七三一八|,|请按位输入|.|金额是一千二百三十四元|,|库存是一千二百三十四件|.");
    check("应付￥1,234.50，退款人民币0.06元，运费9.05元。",
          "应付一千二百三十四元五角|,|退款六分|,|运费九元零五分|.");
    check("余额123.000，费用CNY 3.006，电压12.50V。",
          "余额一百二十三元|,|费用三点零零六元|,|电压十二点五零伏|.");
    check("到账HK$8.02，另计JPY1250，退回₩3000。账单￥2.35万，月费€2.50/mo。",
          "到账八港元二港仙|,|另计一千二百五十日元|,|退回三千韩元|.|账单二点三五万元|,|月费二欧元五十欧分每月|.");
    check("退款￥0.00，找零￥0.01，手续费-￥12.30。",
          "退款零元|,|找零一分|,|手续费负十二元三角|.");
    check("The verification code is 0049-07.", "The|verification|code|is|zero|zero|four|nine|zero|seven|.");
    check("The receipt code is 321-7890.", "The|receipt|code|is|three|two|one|seven|eight|nine|zero|.");
    check("The invoice total is US$1,925.21.",
          "The|invoice|total|is|one|thousand|nine|hundred|twenty|five|dollars|and|twenty|one|cents|.");
    check("The range is $50.00-$100.00. The subscription costs $20/mo.",
          "The|range|is|fifty|dollars|to|one|hundred|dollars|.|The|subscription|costs|twenty|dollars|per|month|.");
    check("The budget is 1.436 billion yuan.", "The|budget|is|one|point|four|three|six|billion|yuan|.");
    check("The amount is $.01 and the adjustment is $20.506.",
          "The|amount|is|one|cent|and|the|adjustment|is|twenty|point|five|zero|six|dollars|.");
    check("实付(USD 1 234.56)，报价USD 15–20，退款1.234,56 EUR。",
          "实付负一千二百三十四美元五十六美分|,|报价十五美元到二十美元|,|退款一千二百三十四欧元五十六欧分|.");
    check("退款80,813.8 USD，实际余额804,813.8 USD。",
          "退款八万零八百一十三美元八十美分|,|实际余额八十万四千八百一十三美元八十美分|.");
    check("美元汇率USD/CNY=7.2345。找零USD 50 cents，调整GBP 1 pence。",
          "美元汇率美元兑人民币七点二三四五|.|找零五十美分|,|调整一便士|.");
    check("The refund is (CHF 1’200.50). The amount is USD 50 cents.",
          "The|refund|is|minus|one|thousand|two|hundred|Swiss|francs|and|fifty|centimes|.|The|amount|is|fifty|cents|.");
    check("The quoted exchange rate is USD/CNY @ 7.2345.",
          "The|quoted|exchange|rate|is|US|dollar|to|Chinese|yuan|at|seven|point|two|three|four|five|.");
    check("The bill is 1 512 071.8906 KES.",
          "The|bill|is|one|million|five|hundred|twelve|thousand|seventy|one|point|eight|nine|zero|six|Kenyan|shillings|.");
    check("The transaction reference number is 013-1399. The load weighs 45 kg.",
          "The|transaction|reference|number|is|zero|one|three|one|three|nine|nine|.|The|load|weighs|forty|five|kilograms|.");
    check("书号ISBN-10: 0‑8044‑2957‑X。", "书号|I|S|B|N|一零|,|零八零四四二九五七|X|.");
    check("The book I read uses 12V. Chapter I is short. Chapter IX is longer.",
          "The|book|I|read|uses|twelve|volts|.|Chapter|one|is|short|.|Chapter|nine|is|longer|.");
    check("第Ⅻ章，升级到ｖ２．１０．３－ｒｃ．１＋４。", "第十二章|,|升级到版本二点十点三|R|C|点一构建四|.");
    check("设备编号USD-000120，电压12V，账单USD 12.50。", "设备编号|U|S|D|零零零一二零|,|电压十二伏|,|账单十二美元五十美分|.");
    check("车牌号是粤B·A0123，车架号是LFP9A22S3P0123045。",
          "车牌号是粤|B|A|零一二三|,|车架号是|L|F|P|九|A|二二|S|三|P|零一二三零四五|.");
    check("网关MAC地址是00:1A:2B:3C:4D:5E。", "网关|MAC|地址是零零冒号一|A|冒号二|B|冒号三|C|冒号四|D|冒号五|E|.");
    check("在东京买票需要¥15000。北京订单¥120.50。", "在东京买票需要一万五千日元|.|北京订单一百二十元五角|.");
    check("The exchange rate is 1.2 USD to EUR.",
          "The|exchange|rate|is|one|point|two|U|S|dollars|to|euros|.");
    check("Ticker symbol is NASDAQ:AAPL. The stock is LOW. The symbol is BRK.B.",
          "Ticker|symbol|is|NASDAQ|,|A|A|P|L|.|The|stock|is|LOW|.|The|symbol|is|B|R|K|dot|B|.");
    check("股票代码为600519.SH，港股代码为00700。香港报价$15.50。",
          "股票代码为六零零五一九点|S|H|,|港股代码为零零七零零|.|香港报价十五港元五十港仙|.");
    check("持仓代码$MSFT，设备编号USD-000120，账单USD $12.50。",
          "持仓代码|M|S|F|T|,|设备编号|U|S|D|零零零一二零|,|账单十二美元五十美分|.");
    check("Device ID is USD-000120. The price is $CAD 5.10 per item.",
          "Device|ID|is|U|S|D|zero|zero|zero|one|two|zero|.|The|price|is|five|Canadian|dollars|and|ten|cents|per|item|.");
    check("加拿大账单$5.10/100g，澳大利亚账单US$40.00。",
          "加拿大账单五加元十加分每一百克|,|澳大利亚账单四十美元|.");
    check("利率变动为236 bp，设备带宽1200bps。误差为−2‱。",
          "利率变动为二百三十六个基点|,|设备带宽一千二百比特每秒|.|误差为负万分之二|.");
    check("The interest rate fell by 25 bps. The bandwidth is 1200bps.",
          "The|interest|rate|fell|by|twenty|five|basis|points|.|The|bandwidth|is|one|thousand|two|hundred|bits|per|second|.");
    check("温度26°C，坐标39°54′26.27″N 116°23′E。东经121.47度。",
          "温度二十六摄氏度|,|坐标北纬三十九度五十四分二十六点二七秒东经一百一十六度二十三分|.|东经一百二十一点四七度|.");
    check("位置geo:-33.867,151.207,-3。温度为24°C。",
          "位置南纬三十三点八六七度东经一百五十一点二零七度海拔负三米|.|温度为二十四摄氏度|.");
    check("化学式Ca(OH)₂、CuSO₄·5H₂O、CO₃²⁻，型号H12，电压24V。",
          "化学式|C|A|左括号|O|H|右括号二|,|C|U|S|O|四点五|H|二|O|,|C|O|三上标二负|,|型号|H|十二|,|电压二十四伏|.");
    check("网址https://www.example.net/assets/item44523?page=3。邮箱team+case00710@example.org。",
          "网址|H|T|T|P|S|冒号斜杠斜杠|W|W|W|点|example|点|net|斜杠|assets|斜杠|item|四四五二三问号|page|等号三|.|"
          "邮箱|team|加号|case|零零七一零|at|example|点|org|.");
    check("GPS reads 40.7128° N, 74.0060° W. The temperature is 20°C.",
          "G|P|S|reads|forty|point|seven|one|two|eight|degrees|north|,|seventy|four|point|zero|zero|six|zero|degrees|west|.|"
          "The|temperature|is|twenty|degrees|Celsius|.");
    check("Apply by Jan 15 2031 at 1:09 p.m. EDT.",
          "Apply|by|january|fifteenth|twenty|thirty|one|at|one|oh|nine|PM|EDT|.");
    check("Email audit.team@example.org. Use 3 2/5 liters.",
          "Email|audit|dot|team|at|example|dot|org|.|Use|three|and|two|fifths|liters|.");
    check("123+4567=4690。", "一百二十三加四千五百六十七等于四千六百九十|.");
    check("1,234+5=1,239。", "一千二百三十四加五等于一千二百三十九|.");
    check("8×9≠70，12÷4≤3，10−3≥6。", "八乘以九不等于七十|,|十二除以四小于等于三|,|十减三大于等于六|.");
    check("7 / 2 = 3.5，3/4，3-5个。", "七除以二等于三点五|,|四分之三|,|三到五个|.");
    check("功率≥12.5W，x≠5，3≤5≤10，√9=3，2^3=8。",
          "功率大于等于十二点五瓦|,|x|不等于五|,|三小于等于五小于等于十|,|根号九等于三|,|二的三次方等于八|.");
    check("浓度5‰，温度−2.5°C。", "浓度千分之五|,|温度负二点五摄氏度|.");
    constexpr std::string_view mixed_question =
        "现在是上午8:05，温度为26.5°C，湿度60%，电源电压是24V。12312+123=？电话10000001023";
    check(mixed_question, "现在是上午八点零五分|,|温度为二十六点五摄氏度|,|湿度百分之六十|,|电源电压是二十四伏|.|"
                          "一万二千三百一十二加一百二十三等于多少|?|电话幺零零零零零零幺零二三");
    check("12312+123 = ?", "一万二千三百一十二加一百二十三等于多少|?");
    check("Solve 5+7=? Call 202-555-0199.",
          "Solve|five|plus|seven|equals|what|?|Call|two|zero|two|five|five|five|zero|one|nine|nine|.");
    check("(415) 620-0194", "four|one|five|,|six|two|zero|,|zero|one|nine|four");
    check("标签𝑥₂⁵，设备SN-0090。", "标签|x|下标二的五次方|,|设备|S|N|零零九零|.");
    check("温度26.5°C，24V，60%。", "温度二十六点五摄氏度|,|二十四伏|,|百分之六十|.");
    check("24V，5V，60%。", "二十四伏|,|五伏|,|百分之六十|.");
    check("Temperature 26.5°C, 24V, 60%.",
          "Temperature|twenty|six|point|five|degrees|Celsius|,|twenty|four|volts|,|sixty|percent|.");
    check("温度26.5°C, output voltage 24V. 电话10000001023。",
          "温度二十六点五摄氏度|,|output|voltage|twenty|four|volts|.|电话幺零零零零零零幺零二三|.");
    constexpr std::string_view time_and_phones =
        "this is a number 1123+123=?, and 112\\119是电话，不是一个9：00要到的地方哦，我们下午3：12分见！"
        "电流是12A，电压是20V，一共20kg，以及温度是20F";
    check(time_and_phones, "this|is|a|number|one|thousand|one|hundred|twenty|three|plus|one|hundred|twenty|three|equals|what|?|,|"
                           "and|幺幺二或幺幺九是电话|,|不是一个九点整要到的地方哦|,|我们下午三点十二分见|!|"
                           "电流是十二安培|,|电压是二十伏|,|一共二十千克|,|以及温度是二十华氏度");
    check("Call 112/119. 112/119是电话。3/4是多少。", "Call|one|one|two|or|one|one|nine|.|幺幺二或幺幺九是电话|.|四分之三是多少|.");
    check("我要看3:12分钟的视频，9:00整。", "我要看三分十二秒的视频|,|九点整|.");
    check("早上9:00，24:00，电流12 A。", "早上九点整|,|二十四点整|,|电流十二安培|.");
    check("9:00整到，9:00整点开始，9:00整理文件。", "九点整到|,|九点整开始|,|九点整整理文件|.");
    check("电容是20F，气温是20F，水温是20C。", "电容是二十法拉|,|气温是二十华氏度|,|水温是二十摄氏度|.");
    constexpr std::string_view daily_units =
        "房间45㎡，水壶1.5L，面粉250g，加2 tbsp油。充电器65W，今天用电3kWh。车速60km/h，血压120/80mmHg。烤箱预热到180°C，烤15–20min。";
    check(daily_units, "房间四十五平方米|,|水壶一点五升|,|面粉二百五十克|,|加二汤匙油|.|充电器六十五瓦|,|今天用电三千瓦时|.|"
                       "车速六十公里每小时|,|血压一百二十比八十毫米汞柱|.|烤箱预热到一百八十摄氏度|,|烤十五到二十分钟|.");
    check("血压120/80。血糖6mmol/L，色温5000K，剂量400IU。",
          "血压一百二十比八十|.|血糖六毫摩尔每升|,|色温五千开尔文|,|剂量四百国际单位|.");
    check("硬盘100MB/s，网络100Mb/s，备份512GB，链路64Mb，接收5G信号。",
          "硬盘一百兆字节每秒|,|网络一百兆比特每秒|,|备份五百一十二吉字节|,|链路六十四兆比特|,|接收五|G|信号|.");
    check("湿度40%-60%，重量500g-1kg，气温−5～−2°C。",
          "湿度百分之四十到百分之六十|,|重量五百克到一千克|,|气温负五到负二摄氏度|.");
    check("There are 2 in the cabinet. The width is 2 in and it weighs 3 lb. Use 2 tbsp and 1 cup.",
          "There|are|two|in|the|cabinet|.|The|width|is|two|inches|and|it|weighs|three|pounds|.|Use|two|tablespoons|and|one|cup|.");
    constexpr std::string_view unit_context =
        "The mattress is 20 in thick. There are 2 in the cabinet. It tips the scale at 20G. Give it 20m before reopening."
        "这是12A登机口，插座额定12A。净电荷20C，室温20C。";
    check(unit_context, "The|mattress|is|twenty|inches|thick|.|There|are|two|in|the|cabinet|.|It|tips|the|scale|at|twenty|grams|.|"
                        "Give|it|twenty|minutes|before|reopening|.|这是十二|A|登机口|,|插座额定十二安培|.|净电荷二十库仑|,|室温二十摄氏度|.");
    check("The video was exported at 7K, and the lamp color temperature is 4000K.",
          "The|video|was|exported|at|seven|K|,|and|the|lamp|color|temperature|is|four|thousand|kelvins|.");
    check("The device ID is 4C and the thermometer displayed 12C.",
          "The|device|ID|is|four|C|and|the|thermometer|displayed|twelve|degrees|Celsius|.");
    check("设备编号4C，水温也是4C。", "设备编号四|C|,|水温也是四摄氏度|.");
    check("The waiting duration is 13m and the cable is 6m.",
          "The|waiting|duration|is|thirteen|minutes|and|the|cable|is|six|meters|.");
    check("等待时长13m，线长6m。", "等待时长十三分钟|,|线长六米|.");
    check("The waiting duration is 10–13m.", "The|waiting|duration|is|ten|to|thirteen|minutes|.");
    check("Delivery takes 3d, 4h, and 12m.",
          "Delivery|takes|three|days|,|four|hours|,|and|twelve|minutes|.");
    check("It took 13m 5s.", "It|took|thirteen|minutes|five|seconds|.");
    check("To illustrate: It took 13m to finish.", "To|illustrate|,|It|took|thirteen|minutes|to|finish|.");
    check("It took 13m of cable to finish the installation.",
          "It|took|thirteen|meters|of|cable|to|finish|the|installation|.");
    check("活动耗时 2 h，13 m。", "活动耗时二小时|,|十三分钟|.");
    check("运行10m2秒。面积10m2，容积10m3。",
          "运行十分钟二秒|.|面积十平方米|,|容积十立方米|.");
    check("持续2h13m5s。", "持续二小时十三分钟五秒|.");
    check("Elapsed: 2h, 10–13m.", "Elapsed|,|two|hours|,|ten|to|thirteen|minutes|.");
    check("Track length 2.3km, 13m, and 5cm.",
          "Track|length|two|point|three|kilometers|,|thirteen|meters|,|and|five|centimeters|.");
    check("He drove 13m in 5s.", "He|drove|thirteen|meters|in|five|seconds|.");
    check("2h, 13m cable.", "two|hours|,|thirteen|meters|cable|.");
    check("They paid the rent--$7 a month.", "They|paid|the|rent|seven|dollars|a|month|.");
    check("Cost:---£7 for the whole box.", "Cost|,|seven|pounds|for|the|whole|box|.");
    check("They paused -- 7 seconds to breathe.", "They|paused|seven|seconds|to|breathe|.");
    check("费用如下--¥7。余额 -¥7。", "费用如下七元|.|余额负七元|.");
    check("The refund was -- -$7.", "The|refund|was|minus|seven|dollars|.");
    check("Compute x--3=8.", "Compute|x|minus|negative|three|equals|eight|.");
    check("线长10–13m。", "线长十到十三米|.");
    check("Operating temperature −20–+50°C.",
          "Operating|temperature|minus|twenty|to|plus|fifty|degrees|Celsius|.");
    check("温度范围−20–+50°C。", "温度范围负二十到正五十摄氏度|.");
    check("The range is 2.5–4.75.", "The|range|is|two|point|five|to|four|point|seven|five|.");
    check("Compute 5–2=3.", "Compute|five|minus|two|equals|three|.");
    check("Model number 410–415.", "Model|number|four|one|zero|four|one|five|.");
    check("In Genesis 6:14-16 the ark is described.",
          "In|Genesis|chapter|six|verses|fourteen|to|sixteen|the|ark|is|described|.");
    check("See 2 Corinthians 5:17.", "See|two|Corinthians|chapter|five|verse|seventeen|.");
    check("Read John 3:36–4:3.", "Read|John|chapter|three|verse|thirty|six|to|chapter|four|verse|three|.");
    check("Notify Mark 8:30 AM.", "Notify|Mark|eight|thirty|AM|.");
    check("Rack John 3:16.", "Rack|John|three|sixteen|.");
    check("滤波电容标称值8F，候机区域8A。", "滤波电容标称值八法拉|,|候机区域八|A|.");
    check("We need a piece 20 in long. Leave 20 in the box.",
          "We|need|a|piece|twenty|inches|long|.|Leave|twenty|in|the|box|.");
    constexpr std::string_view unicode_units =
        "药量12 ㎖，水箱2㎥，频率10㎓，电流20㎀，输入5㎹，温度１８℃，湿度60﹪。身高5′10″，方向45°30′10″。";
    check(unicode_units, "药量十二毫升|,|水箱二立方米|,|频率十吉赫兹|,|电流二十皮安|,|输入五兆伏|,|温度十八摄氏度|,|"
                         "湿度百分之六十|.|身高五英尺十英寸|,|方向四十五度三十分十秒|.");
    check("Height is 5′10″.", "Height|is|five|feet|ten|inches|.");
    check("比分9:00，配比09:02。", "比分九比零|,|配比九比二|.");
    check("重新连接。", "重新连接|.");

    check("Add ¾ of a cup, then 2½ liters.", "Add|three|quarters|of|a|cup|,|then|two|and|a|half|liters|.");
    check("倒入⅜杯水，再等2½小时。", "倒入八分之三杯水|,|再等二又二分之一小时|.");
    check("Use 1/2–3/4 of an inch.", "Use|one|half|to|three|quarters|of|an|inch|.");
    check("Use 1/2 kg–3/4 kg.", "Use|one|half|kilograms|to|three|quarters|kilograms|.");
    check("Use 2½–3 kg.", "Use|two|and|a|half|to|three|kilograms|.");
    check("Read 1 1/2–2 3/4 cups.", "Read|one|and|a|half|to|two|and|three|quarters|cups|.");
    check("比例为负½–+¾。", "比例为负二分之一到正四分之三|.");
    check("厚度½–¾英寸。", "厚度二分之一到四分之三英寸|.");
    check("Compute 1/2–3/4=−1/4.",
          "Compute|one|divided|by|two|minus|three|divided|by|four|equals|negative|one|divided|by|four|.");
    check("Use −¼ kg.", "Use|minus|one|quarter|kilogram|.");
    check("Use B2A23C on the controller.", "Use|B|two|A|twenty|three|C|on|the|controller|.");
    check("C6H12O6.", "C|six|H|twelve|O|six|.");
    check("Voltage 12V and current 24A.", "Voltage|twelve|volts|and|current|twenty|four|amps|.");
    check("The train leaves at 15:00. The countdown timer is 15:00.",
          "The|train|leaves|at|fifteen|hundred|.|The|countdown|timer|is|fifteen|minutes|zero|seconds|.");
    check("World War II ended in 1945. The access code ended in 1945.",
          "World|War|two|ended|in|nineteen|forty|five|.|The|access|code|ended|in|one|nine|four|five|.");
    check("The fair in 1893 and the novel Home (1878) were discussed.",
          "The|fair|in|eighteen|ninety|three|and|the|novel|Home|eighteen|seventy|eight|were|discussed|.");
    check("The years from 1862 to 1870 changed lives.",
          "The|years|from|eighteen|sixty|two|to|eighteen|seventy|changed|lives|.");
    check("Clara James (1801–1869) lived in London.",
          "Clara|James|eighteen|oh|one|to|eighteen|sixty|nine|lived|in|London|.");
    check("Ludwig van Beethoven (1770-1827) composed.",
          "Ludwig|van|Beethoven|seventeen|seventy|to|eighteen|twenty|seven|composed|.");
    check("There was one more composer--Clara James (1801-1869).",
          "There|was|one|more|composer|Clara|James|eighteen|oh|one|to|eighteen|sixty|nine|.");
    check("During the famine years between 1863 and 1870, they left.",
          "During|the|famine|years|between|eighteen|sixty|three|and|eighteen|seventy|,|they|left|.");
    check("The profile lists Eugene D'Albert (1864-).",
          "The|profile|lists|Eugene|D'Albert|eighteen|sixty|four|.");
    check("During 1862-1870 it grew.", "During|eighteen|sixty|two|to|eighteen|seventy|it|grew|.");
    check("Model Code (1801-1869) is invalid.",
          "Model|Code|one|thousand|eight|hundred|one|minus|one|thousand|eight|hundred|sixty|nine|is|invalid|.");
    check("The serial number is Orion Prime (1801-1869).",
          "The|serial|number|is|Orion|Prime|one|thousand|eight|hundred|one|minus|one|thousand|eight|hundred|sixty|nine|.");
    check("Compute (1801-1869) + 10.",
          "Compute|open|parenthesis|one|thousand|eight|hundred|one|minus|one|thousand|eight|hundred|sixty|nine|close|parenthesis|plus|ten|.");
    check("A sheet measured 1800 in Width.", "A|sheet|measured|one|thousand|eight|hundred|inches|Width|.");
    check("There were 1789 in France.", "There|were|one|thousand|seven|hundred|eighty|nine|in|France|.");
    check("Major-general. 1910.", "Major|general|.|nineteen|ten|.");
    check("Headed an expedition to the Antarctic. 1901.",
          "Headed|an|expedition|to|the|Antarctic|.|nineteen|oh|one|.");
    check("ARRIVAL FROM NORFOLK, VA. 1857.", "ARRIVAL|FROM|NORFOLK|,|VA|.|eighteen|fifty|seven|.");
    check("The invention reduced the price of horses between 1890 and 1895.",
          "The|invention|reduced|the|price|of|horses|between|eighteen|ninety|and|eighteen|ninety|five|.");
    check("He served between 1893 and 1897, and between 1898 and 1900.",
          "He|served|between|eighteen|ninety|three|and|eighteen|ninety|seven|,|and|between|eighteen|ninety|eight|and|nineteen|hundred|.");
    check("The price of horses was between 1890 and 1895.",
          "The|price|of|horses|was|between|one|thousand|eight|hundred|ninety|and|one|thousand|eight|hundred|ninety|five|.");
    check("In the previous century demand rose; by 1820 its actual price showed a decline.",
          "In|the|previous|century|demand|rose|.|by|eighteen|twenty|its|actual|price|showed|a|decline|.");
    check("The fall of Quebec soon followed (1759).",
          "The|fall|of|Quebec|soon|followed|seventeen|fifty|nine|.");
    check("The 1863 accident took place near the mill.",
          "The|eighteen|sixty|three|accident|took|place|near|the|mill|.");
    check("The 1863 accident claims are now closed.",
          "The|one|thousand|eight|hundred|sixty|three|accident|claims|are|now|closed|.");
    check("The famine of 1847 broke up those schools.",
          "The|famine|of|eighteen|forty|seven|broke|up|those|schools|.");
    check("Read the edition published at Cologne, 1666, in the original type.",
          "Read|the|edition|published|at|Cologne|,|sixteen|sixty|six|,|in|the|original|type|.");
    check("In 1906 Edith Cavell left the English hospitals.",
          "In|nineteen|oh|six|Edith|Cavell|left|the|English|hospitals|.");
    check("In the spring of 1807 two canoes arrived.",
          "In|the|spring|of|eighteen|oh|seven|two|canoes|arrived|.");
    check("We travelled during Christmas week, 1854, and returned the next month.",
          "We|travelled|during|Christmas|week|,|eighteen|fifty|four|,|and|returned|the|next|month|.");
    check("The dispute renewed quadrennially in 1820, in 1824, and in 1828--each time it grew.",
          "The|dispute|renewed|quadrennially|in|eighteen|twenty|,|in|eighteen|twenty|four|,|and|in|"
          "eighteen|twenty|eight|each|time|it|grew|.");
    check("Major crises recurred, notably in 1866, 1884, and we might add, 1903.",
          "Major|crises|recurred|,|notably|in|eighteen|sixty|six|,|eighteen|eighty|four|,|and|we|might|add|,|"
          "nineteen|oh|three|.");
    check("He studied law at Leipzig in 1828 and in Heidelberg in 1829.",
          "He|studied|law|at|Leipzig|in|eighteen|twenty|eight|and|in|Heidelberg|in|eighteen|twenty|nine|.");
    check("It was in 1862 that, despite opposition, the route was agreed.",
          "It|was|in|eighteen|sixty|two|that|,|despite|opposition|,|the|route|was|agreed|.");
    check("We could ring up 3771A Gerrard.", "We|could|ring|up|three|seven|seven|one|A|Gerrard|.");
    check("The measured current was 3771A.", "The|measured|current|was|three|thousand|seven|hundred|seventy|one|amps|.");
    check("{1625.} No sooner had Charles arrived than the council opened.",
          "sixteen|twenty|five|.|No|sooner|had|Charles|arrived|than|the|council|opened|.");
    check("Joined the 7th Hussars. 1898.", "Joined|the|seventh|Hussars|.|eighteen|ninety|eight|.");
    check("The classes of 1861, 1862, and 1859.",
          "The|classes|of|eighteen|sixty|one|,|eighteen|sixty|two|,|and|eighteen|fifty|nine|.");
    check("The classes of 1861 and 1862 are listed.",
          "The|classes|of|eighteen|sixty|one|and|eighteen|sixty|two|are|listed|.");
    check("In 1891 a convention adopted the standard.",
          "In|eighteen|ninety|one|a|convention|adopted|the|standard|.");
    check("She spent from 1907 to 1910 in scientific investigation.",
          "She|spent|from|nineteen|oh|seven|to|nineteen|ten|in|scientific|investigation|.");
    check("From A.D. 1414 up to 1832 several outbreaks were recorded.",
          "From|AD|fourteen|fourteen|up|to|eighteen|thirty|two|several|outbreaks|were|recorded|.");
    check("Ancient Holland, A.D. 1414.", "Ancient|Holland|,|AD|fourteen|fourteen|.");
    check("A. D. 1818.", "AD|eighteen|eighteen|.");
    check("B.C.E. 442.", "BCE|four|forty|two|.");
    check("A.D. 1414 to 1416.", "AD|fourteen|fourteen|to|fourteen|sixteen|.");
    check("A.D. 1603-1606.", "AD|sixteen|oh|three|to|sixteen|oh|six|.");
    check("A.D. 1345-54.", "AD|thirteen|forty|five|to|fifty|four|.");
    check("A.D. 1603-1606 volts.",
          "AD|one|thousand|six|hundred|three|minus|one|thousand|six|hundred|six|volts|.");
    check("A.D. 1414 volts.", "AD|one|thousand|four|hundred|fourteen|volts|.");
    check("日志。A.D. 1414.", "日志|.|AD|fourteen|fourteen|.");
    check("[BORN 1537.", "BORN|fifteen|thirty|seven|.");
    check("DIED 1587.]", "DIED|fifteen|eighty|seven|.");
    check("In 1813 Dr. Wells spoke.", "In|eighteen|thirteen|doctor|Wells|spoke|.");
    check("In 1813 Main Street.", "In|one|thousand|eight|hundred|thirteen|Main|Street|.");
    check("In 1328 a treaty was signed.", "In|thirteen|twenty|eight|a|treaty|was|signed|.");
    check("In 1290 they were banished.", "In|twelve|ninety|they|were|banished|.");
    check("In 1880 Professor Trowbridge transmitted a signal.",
          "In|eighteen|eighty|Professor|Trowbridge|transmitted|a|signal|.");
    check("In 1328 Treaty Road there is a shop.",
          "In|one|thousand|three|hundred|twenty|eight|Treaty|Road|there|is|a|shop|.");
    check("Between 1790 and 1800, she managed the farm.",
          "Between|seventeen|ninety|and|eighteen|hundred|,|she|managed|the|farm|.");
    check("Between 1800 and 1930, she managed the desk.",
          "Between|one|thousand|eight|hundred|and|one|thousand|nine|hundred|thirty|,|she|managed|the|desk|.");
    check("Attempts had been made in 1895 and 1899 to introduce changes.",
          "Attempts|had|been|made|in|eighteen|ninety|five|and|eighteen|ninety|nine|to|introduce|changes|.");
    check("The king in the autumn of 1313 sent his brother.",
          "The|king|in|the|autumn|of|thirteen|thirteen|sent|his|brother|.");
    check("At 1328 A Treaty Road.", "At|thirteen|twenty|eight|A|Treaty|Road|.");
    check("The porter waited at Number 17, Banton Street.",
          "The|porter|waited|at|Number|seventeen|,|Banton|Street|.");
    check("Hall, the author of ‘Satires,’ 1598, wrote more.",
          "Hall|,|the|author|of|Satires|,|fifteen|ninety|eight|,|wrote|more|.");
    check("They stayed until Christmas 1847.", "They|stayed|until|Christmas|eighteen|forty|seven|.");
    check("The build Christmas 1847 failed.", "The|build|Christmas|one|thousand|eight|hundred|forty|seven|failed|.");
    check("By 1659 it had been arranged.", "By|sixteen|fifty|nine|it|had|been|arranged|.");
    check("He gave her another 25 roubles.", "He|gave|her|another|twenty|five|roubles|.");
    check("Between 1812 and 1814 Dr. Wells made experiments.",
          "Between|eighteen|twelve|and|eighteen|fourteen|doctor|Wells|made|experiments|.");
    check("The result was between 1812 and 1814 samples.",
          "The|result|was|between|one|thousand|eight|hundred|twelve|and|one|thousand|eight|hundred|fourteen|samples|.");
    check("1838 to 1840--Reelected to State legislature.",
          "eighteen|thirty|eight|to|eighteen|forty|Reelected|to|State|legislature|.");
    check("CHAPTER I -- THE BOY, 1727-1741",
          "CHAPTER|one|THE|BOY|,|seventeen|twenty|seven|to|seventeen|forty|one");
    check("The Boy of the Canongate: 1771-1832",
          "The|Boy|of|the|Canongate|,|seventeen|seventy|one|to|eighteen|thirty|two");
    check("Sensor Model: 1771-1832",
          "Sensor|Model|,|one|thousand|seven|hundred|seventy|one|minus|one|thousand|eight|hundred|thirty|two");
    check("Calculate the Difference: 1771-1832",
          "Calculate|the|Difference|,|one|thousand|seven|hundred|seventy|one|minus|one|thousand|eight|hundred|thirty|two");
    check("Test Scores: 1771-1832",
          "Test|Scores|,|one|thousand|seven|hundred|seventy|one|minus|one|thousand|eight|hundred|thirty|two");
    check("Married Frances Warren. 1906.", "Married|Frances|Warren|.|nineteen|oh|six|.");
    check("Entered U. S. Military Academy, West Point. 1886.",
          "Entered|U|.|S|.|Military|Academy|,|West|Point|.|eighteen|eighty|six|.");
    check("His term of service in the Philippines was from 1899 to 1903.",
          "His|term|of|service|in|the|Philippines|was|from|eighteen|ninety|nine|to|nineteen|oh|three|.");
    check("The breed dates from about 1877 to 1879.",
          "The|breed|dates|from|about|eighteen|seventy|seven|to|eighteen|seventy|nine|.");
    check("The events were dated 1803, 1825, and 1838.",
          "The|events|were|dated|eighteen|oh|three|,|eighteen|twenty|five|,|and|eighteen|thirty|eight|.");
    check("Of the explosions on record, the most violent were those of 1716, 1749, and 1754.",
          "Of|the|explosions|on|record|,|the|most|violent|were|those|of|seventeen|sixteen|,|"
          "seventeen|forty|nine|,|and|seventeen|fifty|four|.");
    check("The eruptions include those of 1849 and 1872 when the volcano was active.",
          "The|eruptions|include|those|of|eighteen|forty|nine|and|eighteen|seventy|two|when|the|volcano|was|active|.");
    check("The disturbance continued seven years, from 1524, to 1531.",
          "The|disturbance|continued|seven|years|,|from|fifteen|twenty|four|to|fifteen|thirty|one|.");
    check("The reading varied from 1524, to 1531 volts.",
          "The|reading|varied|from|one|thousand|five|hundred|twenty|four|,|to|one|thousand|five|hundred|thirty|one|volts|.");
    check("They arrived, in 1499, with Louis XII. Later, between 1499 and 1515, they changed sides.",
          "They|arrived|,|in|fourteen|ninety|nine|,|with|Louis|the|twelfth|.|Later|,|between|fourteen|ninety|nine|and|"
          "fifteen|fifteen|,|they|changed|sides|.");
    check("The eclipses of 1900 and 1905, for instance, were seen.",
          "The|eclipses|of|nineteen|hundred|and|nineteen|oh|five|,|for|instance|,|were|seen|.");
    check("ENLARGED, 1795.", "ENLARGED|,|seventeen|ninety|five|.");
    check("RESTORED, 1844 backups.", "RESTORED|,|one|thousand|eight|hundred|forty|four|backups|.");
    check("If the temperature on each inch be 100, or 1200 for all, the result changes.",
          "If|the|temperature|on|each|inch|be|one|hundred|,|or|one|thousand|two|hundred|for|all|,|the|result|changes|.");
    check("The temperature sensor PIN is 1200.", "The|temperature|sensor|PIN|is|one|two|zero|zero|.");
    check("The whole island, which is 4000 square miles in extent, is volcanic.",
          "The|whole|island|,|which|is|four|thousand|square|miles|in|extent|,|is|volcanic|.");
    check("Slowly he extracted 300 francs in gold.",
          "Slowly|he|extracted|three|hundred|francs|in|gold|.");
    check("At present there are in its crater, which has a depth of 700 or 800 feet, neither steam nor ash.",
          "At|present|there|are|in|its|crater|,|which|has|a|depth|of|seven|hundred|or|eight|hundred|feet|,|"
          "neither|steam|nor|ash|.");
    check("The depth is 700 or 800 m.", "The|depth|is|seven|hundred|or|eight|hundred|meters|.");
    check("The PIN is 0700 or 0800.", "The|PIN|is|zero|seven|zero|zero|or|zero|eight|zero|zero|.");
    check("Position: latitude 15 53, longitude 148 30 W.",
          "Position|,|latitude|fifteen|degrees|fifty|three|minutes|,|longitude|one|hundred|forty|eight|degrees|"
          "thirty|minutes|west|.");
    check("Coordinates: latitude 01 01.5 N, longitude 180 00 W.",
          "Coordinates|,|latitude|one|degree|one|point|five|minutes|north|,|longitude|one|hundred|eighty|"
          "degrees|zero|minutes|west|.");
    check("The heater consumes 30 W.", "The|heater|consumes|thirty|watts|.");
    check("She was born in New York in 1711--but five years before him.",
          "She|was|born|in|New|York|in|seventeen|eleven|but|five|years|before|him|.");
    check("The drive was made in New York in 1711 kHz mode.",
          "The|drive|was|made|in|New|York|in|one|thousand|seven|hundred|eleven|kilohertz|mode|.");
    check("The residents were exiled during 1515 and 1516.",
          "The|residents|were|exiled|during|fifteen|fifteen|and|fifteen|sixteen|.");
    check("The generator was operated during 1515 and 1516 hours.",
          "The|generator|was|operated|during|one|thousand|five|hundred|fifteen|and|one|thousand|"
          "five|hundred|sixteen|hours|.");
    check("In the year 1857 and 1858, the policy changed.",
          "In|the|year|eighteen|fifty|seven|and|eighteen|fifty|eight|,|the|policy|changed|.");
    check("On New Year's Day, 1733, I received my presents.",
          "On|New|Year's|Day|,|seventeen|thirty|three|,|I|received|my|presents|.");
    check("At 10 or 11 he attempted to call again.", "At|ten|or|eleven|he|attempted|to|call|again|.");
    check("At 010 or 011 he looked up the codes.", "At|zero|one|zero|or|zero|one|one|he|looked|up|the|codes|.");
    check("Hilborough, August 23d, 1801.", "Hilborough|,|august|twenty|third|eighteen|oh|one|.");
    check("On the 2d of January 1881 the ship turned south.",
          "On|the|second|of|january|eighteen|eighty|one|the|ship|turned|south|.");
    check("The sample says 23d 1801.", "The|sample|says|twenty|three|days|one|eight|zero|one|.");
    check("At last she gave them 50 copecks.", "At|last|she|gave|them|fifty|copecks|.");
    check("Three times, indeed--in 1727, 1779, and 1792--France disputed the claim.",
          "Three|times|,|indeed|in|seventeen|twenty|seven|,|seventeen|seventy|nine|,|and|"
          "seventeen|ninety|two|France|disputed|the|claim|.");
    check("The explosions were recorded, but the samples were those of 1716, 1749, and 1754.",
          "The|explosions|were|recorded|,|but|the|samples|were|those|of|one|thousand|seven|hundred|sixteen|,|"
          "one|thousand|seven|hundred|forty|nine|,|and|one|thousand|seven|hundred|fifty|four|.");
    check("South African campaign. 1901.", "South|African|campaign|.|nineteen|oh|one|.");
    check("Sales campaign. 1901.", "Sales|campaign|.|one|thousand|nine|hundred|one|.");
    check("The crises of the century occurred in 1763, 1783, 1793.",
          "The|crises|of|the|century|occurred|in|seventeen|sixty|three|,|seventeen|eighty|three|,|seventeen|ninety|three|.");
    check("We found serial numbers 1803, 1825, and 1838.",
          "We|found|serial|numbers|one|eight|zero|three|,|one|thousand|eight|hundred|twenty|five|,|and|one|thousand|eight|hundred|thirty|eight|.");
    check("300 debtors and 182 felons were recorded.",
          "three|hundred|debtors|and|one|hundred|eighty|two|felons|were|recorded|.");
    check("The code is 182 felons.", "The|code|is|one|eight|two|felons|.");
    check("She obtained a score of 212.", "She|obtained|a|score|of|two|hundred|twelve|.");
    check("In 1818 prisoners awaiting trial, were at length relieved.",
          "In|eighteen|eighteen|prisoners|awaiting|trial|,|were|at|length|relieved|.");
    check("In 1902 bills passed both Houses of Congress.",
          "In|nineteen|oh|two|bills|passed|both|Houses|of|Congress|.");
    check("In 1818 prisoners awaiting trial, symptoms were reported.",
          "In|one|thousand|eight|hundred|eighteen|prisoners|awaiting|trial|,|symptoms|were|reported|.");
    check("In 1933 you and I knew it was time.", "In|nineteen|thirty|three|you|and|I|knew|it|was|time|.");
    check("In 1465 Sweynheim and Pannartz began printing.",
          "In|fourteen|sixty|five|Sweynheim|and|Pannartz|began|printing|.");
    check("1963, Lawson inquired about the incident.",
          "nineteen|sixty|three|,|Lawson|inquired|about|the|incident|.");
    check("Since the 1960 Presidential campaign, the rule has changed.",
          "Since|the|nineteen|sixty|Presidential|campaign|,|the|rule|has|changed|.");
    check("From 1832 to 1844 not a single person had been admitted.",
          "From|eighteen|thirty|two|to|eighteen|forty|four|not|a|single|person|had|been|admitted|.");
    check("From 1832 to 1844 MHz not a single person had noticed the fault.",
          "From|one|thousand|eight|hundred|thirty|two|to|one|thousand|eight|hundred|forty|four|megahertz|"
          "not|a|single|person|had|noticed|the|fault|.");
    check("A report dated 1820, explains the incident.",
          "A|report|dated|eighteen|twenty|,|explains|the|incident|.");
    check("Thanksgiving of 1962 until November 23, 1963.",
          "Thanksgiving|of|nineteen|sixty|two|until|november|twenty|third|nineteen|sixty|three|.");
    check("The samples were dated 1803, 1825.5, and 1838.",
          "The|samples|were|dated|one|thousand|eight|hundred|three|,|one|thousand|eight|hundred|twenty|five|point|five|,|and|one|thousand|eight|hundred|thirty|eight|.");
    check("The years 1889 to 1892 witnessed a change.",
          "The|years|eighteen|eighty|nine|to|eighteen|ninety|two|witnessed|a|change|.");
    check("In 1837-39 came two crises.", "In|eighteen|thirty|seven|to|thirty|nine|came|two|crises|.");
    check("During the war of 1870-71, many left.",
          "During|the|war|of|eighteen|seventy|to|seventy|one|,|many|left|.");
    check("[640 A.D.]", "six|forty|A|D");
    check("The chronicle ends. [634 A.D.]", "The|chronicle|ends|.|six|thirty|four|A|D");
    check("The settlement dates to 350 B.C.E.", "The|settlement|dates|to|three|fifty|B|C|E|.");
    check("记录于 640 A.D.，发生日食。", "记录于公元六四零年|,|发生日食|.");
    // Year labels have the same digit reading with or without spaces.
    check("公元前 640 年。", "公元前六四零年|.");
    check("公元前640年。", "公元前六四零年|.");
    check("请在 23:59 关灯。", "请在二十三点五十九分关灯|.");
    check("视频播放到 05:20。", "视频播放到五分二十秒|.");
    check("请把外卖送到 12 号楼 3 单元 502 室。", "请把外卖送到十二号楼三单元五零二室|.");
    check("来电号码是 010-12345678。", "来电号码是零一零一二三四五六七八|.");
    check("现在已经是 2026 年了。", "现在已经是二零二六年了|.");
    check("车次为 2026 次，发车日期为 2026 年 6 月 5 日。", "车次为二零二六次|,|发车日期为二零二六年六月五日|.");
    check("全年运行车次为 2026 次。", "全年运行车次为二千零二十六次|.");
    check("检票口是 12 号。", "检票口是十二号|.");
    check("传承已超过 1000 年。", "传承已超过一千年|.");
    check("工程需要 1500 到 1600 年才能完成。", "工程需要一千五百到一千六百年才能完成|.");
    check("请乘坐 G128 次列车。", "请乘坐|G|一二八次列车|.");
    check("请在 ESP32-S3 上测试 ASR 和 TTS。", "请在|ESP|三十二|S|三上测试|ASR|和|TTS|.");
    check("模型使用 W8A8，保留 INT8 和 FP32 权重。", "模型使用|W|八|A|八|,|保留|I|N|T|八和|F|P|三十二权重|.");
    check("ESP32-P4 is ready.", "ESP|thirty|two|P|four|is|ready|.");
    check("这是 32 mHz。", "这是三十二毫赫兹|.");
    check("今天是二零二六年十二月二十八日 13:01:30。", "今天是二零二六年十二月二十八日十三点零一分三十秒|.");
    check("寿命可达 1000 到 1500 年。", "寿命可达一千到一千五百年|.");
    check("从 1000 到 1500 年之间。", "从一零零零年到一五零零年之间|.");
    check("他比我早毕业 23 年。", "他比我早毕业二十三年|.");
    check("23 年那场比赛。", "二三年那场比赛|.");
    check("请使用 ESP32 S3。", "请使用|ESP|三十二|S|三|.");
    check("请引用 24 年公布的结果。", "请引用二四年公布的结果|.");
    check("请用 24 年完成这个项目。", "请用二十四年完成这个项目|.");
    check("从 24 年起免收手续费。", "从二四年起免收手续费|.");
    check("贷款分 24 年还清。", "贷款分二十四年还清|.");
    check("纸箱上贴着 23 年的合格证。", "纸箱上贴着二三年的合格证|.");
    check("这个纸箱用了 23 年。", "这个纸箱用了二十三年|.");
    check("请拨 10086。", "请拨幺零零八六|.");
    check("拨打 100 次。", "拨打一百次|.");
    check("从 09:35 到 10:25，正好五十分钟。", "从九点三十五分到十点二十五分|,|正好五十分钟|.");
    check("周五 13:40 的提醒。", "周五十三点四十分的提醒|.");
    check("公元前 221 年。", "公元前二二一年|.");
    check("今天是 2026-01-08T08:05:03。", "今天是二零二六年一月八日八点零五分三秒|.");
    check("Vol. 5", "volume|five");
    check("Chapter 3 A GREAT HOUSEHOLD", "Chapter|three|a|GREAT|HOUSEHOLD");
    check("Set the current to 3 A.", "Set|the|current|to|three|amps|.");
    check("He had arisen at 4.30 A. M. to read.", "He|had|arisen|at|four|thirty|AM|to|read|.");
    check("In 1841 and 1846, a similar thing happened.",
          "In|eighteen|forty|one|and|eighteen|forty|six|,|a|similar|thing|happened|.");
    check("He served in the campaign of 1777 and 1778.",
          "He|served|in|the|campaign|of|seventeen|seventy|seven|and|seventeen|seventy|eight|.");
    check("The year of our Lord 1850 something.", "The|year|of|our|Lord|eighteen|fifty|something|.");
    check("From 1880 to 1885, while very busy, Edison planned the system.",
          "From|eighteen|eighty|to|eighteen|eighty|five|,|while|very|busy|,|Edison|planned|the|system|.");
    check("From 1815 to 1830, he practiced; from 1830 to 1848, he painted.",
          "From|eighteen|fifteen|to|eighteen|thirty|,|he|practiced|.|from|eighteen|thirty|to|"
          "eighteen|forty|eight|,|he|painted|.");
    check("From 1815 to 1830 MHz, he recorded the readings.",
          "From|one|thousand|eight|hundred|fifteen|to|one|thousand|eight|hundred|thirty|megahertz|,|"
          "he|recorded|the|readings|.");
    check("The policy changed, as in the United States from 1866 to 1873, before it was revised.",
          "The|policy|changed|,|as|in|the|United|States|from|eighteen|sixty|six|to|eighteen|seventy|three|,|"
          "before|it|was|revised|.");
    check("She had in 1568-69 taken the widest route.",
          "She|had|in|fifteen|sixty|eight|to|sixty|nine|taken|the|widest|route|.");
    check("The sensor had in 1568-69 seconds finished the run.",
          "The|sensor|had|in|one|thousand|five|hundred|sixty|eight|minus|sixty|nine|seconds|finished|the|run|.");
    check("In 1620 had to intervene to protect his family.",
          "In|sixteen|twenty|had|to|intervene|to|protect|his|family|.");
    check("The tree was blown down in 1820 and its wood is preserved.",
          "The|tree|was|blown|down|in|eighteen|twenty|and|its|wood|is|preserved|.");
    check("This occurred prior to 1830.", "This|occurred|prior|to|eighteen|thirty|.");
    check("This occurred prior to 1830 seconds.",
          "This|occurred|prior|to|one|thousand|eight|hundred|thirty|seconds|.");
    check("He remained by successive reelections from 1834 to 1842.",
          "He|remained|by|successive|reelections|from|eighteen|thirty|four|to|eighteen|forty|two|.");
    check("The period extended from 1898 to 1901.",
          "The|period|extended|from|eighteen|ninety|eight|to|nineteen|oh|one|.");
    check("The waveform period extended from 1898 to 1901.",
          "The|waveform|period|extended|from|one|thousand|eight|hundred|ninety|eight|to|one|thousand|nine|hundred|one|.");
    check("The thirty years ending in 1900 were unusual.",
          "The|thirty|years|ending|in|nineteen|hundred|were|unusual|.");
    check("They met all around 1916-17.", "They|met|all|around|nineteen|sixteen|to|nineteen|seventeen|.");
    check("The 1999-00 season ended.", "The|nineteen|ninety|nine|to|two|thousand|season|ended|.");
    check("The difference is 1916-17.",
          "The|difference|is|one|thousand|nine|hundred|sixteen|minus|seventeen|.");
    check("The result during 1916-17 ms matters.",
          "The|result|during|one|thousand|nine|hundred|sixteen|to|seventeen|milliseconds|matters|.");
    check("The 1915 edition was used.", "The|nineteen|fifteen|edition|was|used|.");
    check("The sample ID 1915 edition was used.", "The|sample|ID|one|nine|one|five|edition|was|used|.");
    check("The edition of 1532 is quite different from that of 1516.",
          "The|edition|of|fifteen|thirty|two|is|quite|different|from|that|of|fifteen|sixteen|.");
    check("Am J Psychiatry 2006 ; 163 : 689 .",
          "Am|J|Psychiatry|two|thousand|six|,|volume|one|hundred|sixty|three|,|page|six|hundred|eighty|nine|.");
    check("J Biol Chem. 1999 Mar 12; 274(8):5001-07.",
          "J|Biol|Chem|.|march|twelfth|nineteen|ninety|nine|,|volume|two|hundred|seventy|four|,|"
          "issue|eight|,|pages|five|thousand|one|to|five|thousand|seven|.");
    check("The exhibition in 1904 contained paintings.", "The|exhibition|in|nineteen|oh|four|contained|paintings|.");
    check("The pestilence had raged a few years back, meaning that of 1484.",
          "The|pestilence|had|raged|a|few|years|back|,|meaning|that|of|fourteen|eighty|four|.");
    check("A book of 500 pages would last half a year.", "A|book|of|five|hundred|pages|would|last|half|a|year|.");
    check("Victory, October 7, [1804.] 2 P.M.",
          "Victory|,|october|seventh|eighteen|oh|four|.|two|PM|.");
    check("Anno Domini 1879.", "Anno|Domini|eighteen|seventy|nine|.");
    check("They joined him on his voyage of 1492.",
          "They|joined|him|on|his|voyage|of|fourteen|ninety|two|.");
    check("She gained 3 caps for England Under 20s.", "She|gained|three|caps|for|England|Under|twenties|.");
    check("The test finished in under 20s.", "The|test|finished|in|under|twenty|seconds|.");
    check("She played for England for under 20s.", "She|played|for|England|for|under|twenty|seconds|.");
    check("Before the close of the following year (1749), they left.",
          "Before|the|close|of|the|following|year|seventeen|forty|nine|,|they|left|.");
    check("The city fell; and in 1763 was signed the Treaty of Paris.",
          "The|city|fell|.|and|in|seventeen|sixty|three|was|signed|the|Treaty|of|Paris|.");
    check("It was in 1782 that the work was completed.",
          "It|was|in|seventeen|eighty|two|that|the|work|was|completed|.");
    check("During the latter part of 1927 my company kept me busy.",
          "During|the|latter|part|of|nineteen|twenty|seven|my|company|kept|me|busy|.");
    check("The print run was an edition of 1500 copies.",
          "The|print|run|was|an|edition|of|one|thousand|five|hundred|copies|.");
    check("Cases 45,254; 47,732; 46,829.",
          "Cases|forty|five|thousand|two|hundred|fifty|four|.|forty|seven|thousand|seven|hundred|thirty|two|.|"
          "forty|six|thousand|eight|hundred|twenty|nine|.");
    check("ARRIVAL FROM WASHINGTON, D.C., etc., 1857.",
          "ARRIVAL|FROM|WASHINGTON|,|DC|,|etc|.|,|eighteen|fifty|seven|.");
    check("ARRIVAL FROM UNIONVILLE, 1857.", "ARRIVAL|FROM|UNIONVILLE|,|eighteen|fifty|seven|.");
    check("35.]--Water, earth, air, and fire.", "thirty|five|.|Water|,|earth|,|air|,|and|fire|.");
    check("Total 50; 20; 11. 中文摘要 123。", "Total|fifty|.|twenty|.|eleven|.|中文摘要一百二十三|.");
    check("The inscription gives her birth and death dates. (1786-1853).",
          "The|inscription|gives|her|birth|and|death|dates|.|seventeen|eighty|six|to|eighteen|fifty|three|.");
    check("Life dates: 1793–1859.", "Life|dates|,|seventeen|ninety|three|to|eighteen|fifty|nine|.");
    check("Life dates (1786-1853)+10.",
          "Life|dates|open|parenthesis|one|thousand|seven|hundred|eighty|six|minus|one|thousand|eight|hundred|"
          "fifty|three|close|parenthesis|plus|ten|.");
    check("JAMES CARTWRIGHT CHAMBERLAYNE Born 1852 Died 1891",
          "JAMES|CARTWRIGHT|CHAMBERLAYNE|Born|eighteen|fifty|two|Died|eighteen|ninety|one");
    check("Born: 1852 Died: 1891",
          "Born|,|eighteen|fifty|two|Died|,|eighteen|ninety|one");
    check("Deaths: 1891 in the official count.",
          "Deaths|,|one|thousand|eight|hundred|ninety|one|in|the|official|count|.");
    check("At half past 10 o'clock, she raised the flag.",
          "At|half|past|ten|o'clock|,|she|raised|the|flag|.");
    check("The compartment was designed for 9 passengers but had 12 in it.",
          "The|compartment|was|designed|for|nine|passengers|but|had|twelve|in|it|.");
    check("He tested it in December of 1956 in Paris.",
          "He|tested|it|in|december|of|nineteen|fifty|six|in|Paris|.");
    check("The sessions ran November 20 to 21, 1963.",
          "The|sessions|ran|november|twentieth|to|twenty|first|nineteen|sixty|three|.");
    check("The sessions ran February 28–29, 2000.",
          "The|sessions|ran|february|twenty|eighth|to|twenty|ninth|two|thousand|.");
    check("The battle was fought May 2nd and 3d, 1863.",
          "The|battle|was|fought|may|second|and|third|eighteen|sixty|three|.");
    check("We met on May 2, 3, and 4, 1863.",
          "We|met|on|may|second|,|third|,|and|fourth|eighteen|sixty|three|.");
    check("We met on May second and third.", "We|met|on|may|second|and|third|.");
    check("We met on May 2 and 3 days later.", "We|met|on|may|second|and|three|days|later|.");
    check("The event ran 2–3 May 1863.",
          "The|event|ran|the|second|to|the|third|of|may|eighteen|sixty|three|.");
    check("The event ran the 2d through 3d of May 1863.",
          "The|event|ran|the|second|through|the|third|of|may|eighteen|sixty|three|.");
    check("We met on February 28 and 29, 2023.",
          "We|met|on|february|twenty|eighth|and|twenty|nine|,|two|thousand|twenty|three|.");
    check("They provided 12 in all.", "They|provided|twelve|in|all|.");
    check("Measure 12 in by 6 in.", "Measure|twelve|inches|by|six|inches|.");
    check("The unit bears serial No. V510210.",
          "The|unit|bears|serial|number|V|five|one|zero|two|one|zero|.");
    check("Enter serial no. K0812 in the log.", "Enter|serial|number|K|zero|eight|one|two|in|the|log|.");
    check("Send the letter to Post Office Box 30016 in New Orleans.",
          "Send|the|letter|to|Post|Office|Box|three|zero|zero|one|six|in|New|Orleans|.");
    check("The package weighs 30016 grams.", "The|package|weighs|thirty|thousand|sixteen|grams|.");
    check("See 24 George III. c. 54, s. 4 (1784).",
          "See|twenty|four|George|the|third|chapter|fifty|four|section|four|seventeen|eighty|four|.");
    check("Compare 8 Anne c. 19 and 5 Elizabeth I. chap. 4.",
          "Compare|eight|Anne|chapter|nineteen|and|five|Elizabeth|the|first|chapter|four|.");
    check("The 1865 Act set the rules.", "The|eighteen|sixty|five|Act|set|the|rules|.");
    check("The model has 1865 Actuators.",
          "The|model|has|one|thousand|eight|hundred|sixty|five|Actuators|.");
    check("The work continued in New Orleans (1954 to 1956).",
          "The|work|continued|in|New|Orleans|nineteen|fifty|four|to|nineteen|fifty|six|.");
    check("The model (1954 to 1956) has an updated revision.",
          "The|model|one|thousand|nine|hundred|fifty|four|to|one|thousand|nine|hundred|fifty|six|"
          "has|an|updated|revision|.");
    check("As late as 1809 and 1812, the site was still in use.",
          "As|late|as|eighteen|oh|nine|and|eighteen|twelve|,|the|site|was|still|in|use|.");
    check("Several cases were brought to light between 1856 and 1873.",
          "Several|cases|were|brought|to|light|between|eighteen|fifty|six|and|eighteen|seventy|three|.");
    check("The volume rose from about 1825 to 1840 liters.",
          "The|volume|rose|from|about|one|thousand|eight|hundred|twenty|five|to|one|thousand|eight|hundred|forty|liters|.");
    check("The years (1786-1853) were important.",
          "The|years|seventeen|eighty|six|to|eighteen|fifty|three|were|important|.");
    check("MY EDUCATION. 1815-1834.", "MY|EDUCATION|.|eighteen|fifteen|to|eighteen|thirty|four|.");
    check("She emigrated (1740 or 1741) with her family.",
          "She|emigrated|seventeen|forty|or|seventeen|forty|one|with|her|family|.");
    check("The access code is (1740 or 1741).",
          "The|access|code|is|one|thousand|seven|hundred|forty|or|one|thousand|seven|hundred|forty|one|.");
    check("It was not until 1272 that the king returned.",
          "It|was|not|until|twelve|seventy|two|that|the|king|returned|.");
    check("The castle was founded as long ago as 1787.",
          "The|castle|was|founded|as|long|ago|as|seventeen|eighty|seven|.");
    check("The figures cover the year 1864, and in the western district, from 1500 to 1858, they are incomplete.",
          "The|figures|cover|the|year|eighteen|sixty|four|,|and|in|the|western|district|,|from|"
          "fifteen|hundred|to|eighteen|fifty|eight|,|they|are|incomplete|.");
    check("The store closes before 1844, and on Monday, from 1500 to 1858, the desk stays open.",
          "The|store|closes|before|one|thousand|eight|hundred|forty|four|,|and|on|Monday|,|from|"
          "one|thousand|five|hundred|to|one|eight|five|eight|,|the|desk|stays|open|.");
    check("Model (1786-1853) appears in our catalog.",
          "Model|one|thousand|seven|hundred|eighty|six|minus|one|thousand|eight|hundred|fifty|three|appears|in|our|catalog|.");
    check("Those times (1848-'49) were turbulent.", "Those|times|eighteen|forty|eight|to|forty|nine|were|turbulent|.");
    check("The years (1999-'01) were busy.", "The|years|nineteen|ninety|nine|to|two|thousand|one|were|busy|.");
    check("The date of your own letter 1908 tells what?",
          "The|date|of|your|own|letter|nineteen|oh|eight|tells|what|?");
    check("It was made in Japan, about 1920.", "It|was|made|in|Japan|,|about|nineteen|twenty|.");
    check("There were about 1920 copies.", "There|were|about|one|thousand|nine|hundred|twenty|copies|.");
    check("They haul 5 to 6 cwt.", "They|haul|five|to|six|hundredweight|.");
    check("The cargo weighed 1 cwt.", "The|cargo|weighed|one|hundredweight|.");
    check("24.--Russian Beet Soup.", "twenty|four|.|Russian|Beet|Soup|.");
    check("菜单\n24.—Russian Beet Soup.", "菜单|.|twenty|four|.|Russian|Beet|Soup|.");
    check("24.--甜菜汤。", "二十四|.|甜菜汤|.");
    check("From 1800 to 1930, she worked.",
          "From|one|thousand|eight|hundred|to|one|thousand|nine|hundred|thirty|,|she|worked|.");
    check("The budget increased from 1880 to 1885 dollars.",
          "The|budget|increased|from|one|thousand|eight|hundred|eighty|dollars|to|one|thousand|eight|hundred|eighty|five|dollars|.");
    check("He fought in 1643 in defence of the city.", "He|fought|in|sixteen|forty|three|in|defence|of|the|city|.");
    check("The days of that winter of 1776 wore on.", "The|days|of|that|winter|of|seventeen|seventy|six|wore|on|.");
    check("On an average, more than 400 people visited daily.",
          "On|an|average|,|more|than|four|hundred|people|visited|daily|.");
    check("Read February fourteenth, 1919.", "Read|february|fourteenth|nineteen|nineteen|.");
    check("May first propose that we wait.", "May|first|propose|that|we|wait|.");
    check("Total march, 18 1/2 miles.", "Total|march|,|eighteen|and|a|half|miles|.");
    check("The telephone dates back to 1875.", "The|telephone|dates|back|to|eighteen|seventy|five|.");
    check("Johannes Brahms, (1833-1897) wrote music.",
          "Johannes|Brahms|,|eighteen|thirty|three|to|eighteen|ninety|seven|wrote|music|.");
    check("They sold the item in 1841 and 1846 stores.",
          "They|sold|the|item|in|one|thousand|eight|hundred|forty|one|and|one|thousand|eight|hundred|forty|six|stores|.");
    check("Here is the final count.\n54.", "Here|is|the|final|count|.|.|fifty|four|.");
    check("(Please read the count.)\n54.", "Please|read|the|count|.|.|fifty|four|.");
    check("Enter the verification code.\n8876.", "Enter|the|verification|code|.|.|eight|eight|seven|six|.");
    check("Here are today's numbers.\n53.\n54.", "Here|are|today's|numbers|.|.|fifty|three|.|.|fifty|four|.");
    check("现在播报计数。\n54.", "现在播报计数|.|.|五十四|.");
    check("The monitor is ready.\n\n54.", "The|monitor|is|ready|.|.|.|五十四|.");
    check("In 1050, they arrived.", "In|ten|fifty|,|they|arrived|.");
    check("In 1071 came the final disaster.", "In|ten|seventy|one|came|the|final|disaster|.");
    check("The class of 1852 at Yale met again.", "The|class|of|eighteen|fifty|two|at|Yale|met|again|.");
    check("When the revolution in Spain in 1854 began, many left.",
          "When|the|revolution|in|Spain|in|eighteen|fifty|four|began|,|many|left|.");
    check("The campaign of the summer of 1674 thus opened under favouring circumstances.",
          "The|campaign|of|the|summer|of|sixteen|seventy|four|thus|opened|under|favouring|circumstances|.");
    check("He came up the Neponset River in 1621--one has many tales to tell.",
          "He|came|up|the|Neponset|River|in|sixteen|twenty|one|one|has|many|tales|to|tell|.");
    check("The Pilgrim Fathers of 1620 have often been remembered.",
          "The|Pilgrim|Fathers|of|sixteen|twenty|have|often|been|remembered|.");
    check("They found the code 1621--one has a red label.",
          "They|found|the|code|one|thousand|six|hundred|twenty|one|one|has|a|red|label|.");
    check("Read 1621--1624 as a product span.",
          "Read|one|thousand|six|hundred|twenty|one|minus|one|thousand|six|hundred|twenty|four|as|a|product|span|.");
    check("The class of 1920 of the Military Academy.", "The|class|of|nineteen|twenty|of|the|Military|Academy|.");
    check("1846--Elected to the council.", "eighteen|forty|six|Elected|to|the|council|.");
    check("1865—March 4, inaugurated.", "eighteen|sixty|five|march|fourth|,|inaugurated|.");
    check("They stayed throughout the winter of 1830 and 1831.",
          "They|stayed|throughout|the|winter|of|eighteen|thirty|and|eighteen|thirty|one|.");
    check("The Brujon of 1811 was the father of the Brujon of 1832.",
          "The|Brujon|of|eighteen|eleven|was|the|father|of|the|Brujon|of|eighteen|thirty|two|.");
    check("A letter from Dr. Rae in 1854 contained the account.",
          "A|letter|from|doctor|Rae|in|eighteen|fifty|four|contained|the|account|.");
    check("A diary entry by Anna Moreau in 1789 described the assembly.",
          "A|diary|entry|by|Anna|Moreau|in|seventeen|eighty|nine|described|the|assembly|.");
    check("They studied parish registers from 1852 to 1856.",
          "They|studied|parish|registers|from|eighteen|fifty|two|to|eighteen|fifty|six|.");
    check("They kept artifacts brought to the museum as specimens from 1852 to 1856, and described them.",
          "They|kept|artifacts|brought|to|the|museum|as|specimens|from|eighteen|fifty|two|to|eighteen|fifty|six|,|and|described|them|.");
    check("The musician visited this country in 1855 and popularized the piano.",
          "The|musician|visited|this|country|in|eighteen|fifty|five|and|popularized|the|piano|.");
    check("The lab collected samples from 1852 to 1856.",
          "The|lab|collected|samples|from|one|thousand|eight|hundred|fifty|two|to|one|thousand|eight|hundred|fifty|six|.");
    check("He returned to Brussels in 1609 and was then from 1610 ambassador to France for seven years.",
          "He|returned|to|Brussels|in|sixteen|oh|nine|and|was|then|from|sixteen|ten|ambassador|to|France|for|seven|years|.");
    check("Then in 1780 the Ashdown Park Meeting came into existence.",
          "Then|in|seventeen|eighty|the|Ashdown|Park|Meeting|came|into|existence|.");
    check("In the summer of 1880 my father left London.",
          "In|the|summer|of|eighteen|eighty|my|father|left|London|.");
    check("It had become since 1840 a constant factor in politics.",
          "It|had|become|since|eighteen|forty|a|constant|factor|in|politics|.");
    check("The Newmarket Meeting in 1805 was the next fixture.",
          "The|Newmarket|Meeting|in|eighteen|oh|five|was|the|next|fixture|.");
    check("Then in 1780 kg of grain.", "Then|in|one|thousand|seven|hundred|eighty|kilograms|of|grain|.");
    check("The article count went from 1852 to 1856.",
          "The|article|count|went|from|one|thousand|eight|hundred|fifty|two|to|one|thousand|eight|hundred|fifty|six|.");
    check("Tomorrow at 2:40 in the afternoon, the Nautilus will float off.",
          "Tomorrow|at|two|forty|in|the|afternoon|,|the|Nautilus|will|float|off|.");
    check("The recording lasted 2:40 in the afternoon.",
          "The|recording|lasted|two|minutes|forty|seconds|in|the|afternoon|.");
    check("D. A. A. G. for the staff.", "D|A|A|G|for|the|staff|.");
    check("The eruption of 1229, followed by another event.", "The|eruption|of|twelve|twenty|nine|,|followed|by|another|event|.");
    check("It is beyond the 77th parallel.", "It|is|beyond|the|seventy|seventh|parallel|.");
    check("I checked my OTP 42 times.", "I|checked|my|OTP|forty|two|times|.");
    check("The code 42 times out.", "The|code|four|two|times|out|.");
    check("He died at 64.", "He|died|at|sixty|four|.");
    check("I paid 20.", "I|paid|twenty|.");
    check("The passcode is 77th.", "The|passcode|is|seven|seven|T|H|.");
    check("We leave on the 21st of September, 1985.",
          "We|leave|on|the|twenty|first|of|september|nineteen|eighty|five|.");
    check("Their first year, 1883, was difficult.",
          "Their|first|year|,|eighteen|eighty|three|,|was|difficult|.");
    check("As late as 1763, they returned.", "As|late|as|seventeen|sixty|three|,|they|returned|.");
    check("In the year 3000.", "In|the|year|three|thousand|.");
    check("Let the mixture reach 20C.", "Let|the|mixture|reach|twenty|degrees|Celsius|.");
    check("The device ID is 20C.", "The|device|ID|is|two|zero|C|.");
    check("The net charge is 20C.", "The|net|charge|is|twenty|coulombs|.");
    check("We unloaded 462 tons of coal.", "We|unloaded|four|hundred|sixty|two|tons|of|coal|.");
    check("Only 217 of our passengers remained.", "Only|two|hundred|seventeen|of|our|passengers|remained|.");
    check("The password is 217.", "The|password|is|two|one|seven|.");
    check("I can use your card ending in 8876.", "I|can|use|your|card|ending|in|eight|eight|seven|six|.");
    check("Use the card ending in 1910.", "Use|the|card|ending|in|one|nine|one|zero|.");
    check("Dunn scored 40 goals in the tournament.", "Dunn|scored|forty|goals|in|the|tournament|.");
    check("In 1843 he graduated.", "In|eighteen|forty|three|he|graduated|.");
    check("In 1851 one became available.", "In|eighteen|fifty|one|one|became|available|.");
    check("Pope Paul III succeeded Clement VII.",
          "Pope|Paul|the|third|succeeded|Clement|the|seventh|.");
    check("In 1980 tanks were produced.", "In|one|thousand|nine|hundred|eighty|tanks|were|produced|.");
    check("A crowd of 500,000 arrived.", "A|crowd|of|five|hundred|thousand|arrived|.");
    check("In 1857 the harbor was completed.", "In|eighteen|fifty|seven|the|harbor|was|completed|.");
    check("The instrument ID is 1857.", "The|instrument|ID|is|one|eight|five|seven|.");
    check("The lab measured 1857 volts.",
          "The|lab|measured|one|thousand|eight|hundred|fifty|seven|volts|.");
    check("The lab received 1857 samples from the university.",
          "The|lab|received|one|thousand|eight|hundred|fifty|seven|samples|from|the|university|.");
    check("Call extension 1857 when the office is open.",
          "Call|extension|one|eight|five|seven|when|the|office|is|open|.");
    check("They divided 1857 by two and wrote down the result.",
          "They|divided|one|thousand|eight|hundred|fifty|seven|by|two|and|wrote|down|the|result|.");
    check("11st", "eleven|ST");
    check("Spell 11st.", "Spell|eleven|ST|.");
    check("Model 11st.", "Model|eleven|ST|.");
    check("She finished 11st.", "She|finished|eleventh|.");
    check("He was born on the 2th.", "He|was|born|on|the|second|.");
    check("11th", "eleventh");
    check("Their daughter celebrated her 21th birthday.", "Their|daughter|celebrated|her|twenty|first|birthday|.");
    check("They managed to secure 3th place.", "They|managed|to|secure|third|place|.");
    check("Copy 1th into this box.", "Copy|one|TH|into|this|box|.");
    check("The item is marked 11st.", "The|item|is|marked|eleven|ST|.");
    check("Miller, J. (1998).", "Miller|,|J|nineteen|ninety|eight|.");
    check("Miller , J . ; Stone , B . ( 1989 ) .", "Miller|,|J|,|Stone|,|B|nineteen|eighty|nine|.");
    check("Take vitamin C. (1999).", "Take|vitamin|C|.|nineteen|ninety|nine|.");
    check("The total (1983) was recorded.", "The|total|one|thousand|nine|hundred|eighty|three|was|recorded|.");
    check("The ID (1983).", "The|ID|one|nine|eight|three|.");
    check("The cost (1912 - 1924).", "The|cost|one|thousand|nine|hundred|twelve|to|one|thousand|nine|hundred|twenty|four|.");
    check("The band (1965 - 1979) played here.", "The|band|nineteen|sixty|five|to|nineteen|seventy|nine|played|here|.");
    check("Compute (1992 - 1950).", "Compute|open|parenthesis|one|thousand|nine|hundred|ninety|two|minus|one|thousand|nine|hundred|fifty|close|parenthesis|.");
    check("We sold 1,250,000 copies in 2024.",
          "We|sold|one|million|two|hundred|fifty|thousand|copies|in|two|thousand|twenty|four|.");
    check("They had a civilization long before the 6000 years given as the age of the earth.",
          "They|had|a|civilization|long|before|the|six|thousand|years|given|as|the|age|of|the|earth|.");
    check("The army included 5000 footmen, 200 horsemen, and 100 chariots.",
          "The|army|included|five|thousand|footmen|,|two|hundred|horsemen|,|and|one|hundred|chariots|.");
    check("They had 20 hands on board, and their supplies were ready.",
          "They|had|twenty|hands|on|board|,|and|their|supplies|were|ready|.");
    check("The SKU is 6000 years ago.", "The|SKU|is|six|zero|zero|zero|years|ago|.");
    check("Use verification code 0098, three minutes remaining.",
          "Use|verification|code|zero|zero|nine|eight|,|three|minutes|remaining|.");
    check("The rack has 11 or 12 on each side of the panel.",
          "The|rack|has|eleven|or|twelve|on|each|side|of|the|panel|.");
    check("Use extension 11 or 12 on each side of the line.",
          "Use|extension|one|one|or|one|two|on|each|side|of|the|line|.");
    check("The rack has 0011 or 0012 on each side.",
          "The|rack|has|zero|zero|one|one|or|zero|zero|one|two|on|each|side|.");
    check("Compute 11-12. Calculate: 13 - 12. 计算11-12。",
          "Compute|eleven|minus|twelve|.|Calculate|,|thirteen|minus|twelve|.|计算十一减十二|.");
    check("Compute 11-12 weeks of payroll.", "Compute|eleven|to|twelve|weeks|of|payroll|.");
    check("Mix 8 lbs. of meat with 2 oz. of salt. Use 3-oz. gloves.",
          "Mix|eight|pounds|of|meat|with|two|ounces|of|salt|.|Use|three|ounce|gloves|.");
    check("It weighs 8 lbs. Then wrap it. It is 5 ft. 6 in. tall.",
          "It|weighs|eight|pounds|.|Then|wrap|it|.|It|is|five|feet|six|inches|tall|.");
    check("The rate went from 30 per cent. to 12 per cent. of the charge.",
          "The|rate|went|from|thirty|per|cent|to|twelve|per|cent|of|the|charge|.");
    check("Weight is 8 lbs., or a bit more.", "Weight|is|eight|pounds|,|or|a|bit|more|.");
    check("It had disappeared by the 1900's. In the 90s he moved.",
          "It|had|disappeared|by|the|nineteen|hundreds|.|In|the|nineties|he|moved|.");
    check("The 90's were different. Set the timer to 90s.",
          "The|nineties|were|different|.|Set|the|timer|to|ninety|seconds|.");
    check("Coihueco, Chile, South America, 1940.", "Coihueco|,|Chile|,|South|America|,|nineteen|forty|.");
    check("Model, France, 1856.", "Model|,|France|,|one|thousand|eight|hundred|fifty|six|.");
    check("Let us take a sample or two of \"Saki, 1911.\"",
          "Let|us|take|a|sample|or|two|of|Saki|,|nineteen|eleven|.");
    check("The earthquake of 1906 takes rank with other events.",
          "The|earthquake|of|nineteen|oh|six|takes|rank|with|other|events|.");
    check("The lamp gave 500 c.p.", "The|lamp|gave|five|hundred|c|.|p|.");
    check("Maj. Green met Rev. Allen in St. Louis.", "major|Green|met|reverend|Allen|in|saint|Louis|.");
    check("On St. Patrick’s Day, 1909, we marched.",
          "On|saint|Patrick's|Day|,|nineteen|oh|nine|,|we|marched|.");
    check("The abbey was founded by St. Comgall.",
          "The|abbey|was|founded|by|saint|Comgall|.");
    check("King St. Louis returned.", "King|saint|Louis|returned|.");
    check("Meet at St. Martin's Cathedral.", "Meet|at|saint|Martin's|Cathedral|.");
    check("Ship to 314 W. 42nd Street, New York, N.Y. 10036.",
          "Ship|to|three|fourteen|West|forty|second|Street|,|New|York|,|New|York|one|zero|zero|three|six|.");
    check("314 W. 42nd Street NEW YORK, N. Y.",
          "three|fourteen|West|forty|second|Street|,|NEW|YORK|,|New|York|.");
    check("14 N.E. Cedar Road, Albany, N.Y. We arrived.",
          "fourteen|Northeast|Cedar|Road|,|Albany|,|New|York|.|We|arrived|.");
    check("The lamp draws 314 W. The meter shows 8 A.",
          "The|lamp|draws|three|hundred|fourteen|watts|.|The|meter|shows|eight|amps|.");
    check("The shop is at 5 Main St. Patrick will open it.",
          "The|shop|is|at|five|Main|Street|.|Patrick|will|open|it|.");
    check("See No. 5 and Fig. 3 for details.", "See|number|five|and|figure|three|for|details|.");
    check("I work at Apple Inc. We make phones.",
          "I|work|at|Apple|incorporated|.|We|make|phones|.");
    check("Please answer yes/no.", "Please|answer|yes|or|no|.");
    check("She is an actor / producer.", "She|is|an|actor|producer|.");
    check("The drummer/vocalist is late.", "The|drummer|vocalist|is|late|.");
    check("I want to hear the drummer/singer.", "I|want|to|hear|the|drummer|singer|.");
    check("Which role do you prefer, singer/actor?", "Which|role|do|you|prefer|,|singer|or|actor|?");
    check("Read drummer/singer exactly as written.", "Read|drummer|slash|singer|exactly|as|written|.");
    check("Here is my token drummer/singer.", "Here|is|my|token|drummer|slash|singer|.");
    check("Radio Free Europe / Radio Liberty.", "Radio|Free|Europe|,|Radio|Liberty|.");
    check("Path: Cedar Gazette / Harbor Echo.", "Path|,|Cedar|Gazette|slash|Harbor|Echo|.");
    check("Use the path and/or.", "Use|the|path|and|slash|or|.");
    check("Select A and/or B. It was them vs. us.",
          "Select|A|and|or|B|.|It|was|them|versus|us|.");
    check("#1 in sales. The gap is 1 in wide.", "number|one|in|sales|.|The|gap|is|one|inch|wide|.");
    check("He was in his mid 30s. Reset after 30s.",
          "He|was|in|his|mid|thirties|.|Reset|after|thirty|seconds|.");
    check("Open Mon.-Sun. in winter.", "Open|Monday|to|Sunday|in|winter|.");
    check("Monday–Friday, 9 a.m. to 5 p.m.", "Monday|to|Friday|,|nine|AM|to|five|PM|.");
    check("Input voltage 12V-24V.", "Input|voltage|twelve|volts|to|twenty|four|volts|.");
    check("Use 1-413-te-b-1-5 to sign in.",
          "Use|one|four|hundred|thirteen|te|b|one|five|to|sign|in|.");
    check("Open user+ops&qa@example.org.", "Open|user|plus|ops|ampersand|qa|at|example|dot|org|.");
    check("Use A & B or call 123-456-7890.", "Use|A|and|B|or|call|one|two|three|four|five|six|seven|eight|nine|zero|.");
    check("2788 San Tomas Expy, Santa Clara, CA 95051",
          "twenty|seven|eighty|eight|San|Tomas|Expressway|,|Santa|Clara|,|California|nine|five|zero|five|one");
    check("215 East 33rd St., New York, NY 10016-1234",
          "two|fifteen|East|thirty|third|Street|,|New|York|,|New|York|one|zero|zero|one|six|one|two|three|four");
    check("The shop is at 5 Main St. We have 95051 items.",
          "The|shop|is|at|five|Main|Street|.|We|have|ninety|five|thousand|fifty|one|items|.");

    check("The residence is 1234 Fifth Ave, Apt. 10C.",
          "The|residence|is|twelve|thirty|four|Fifth|Avenue|,|Apartment|ten|C|.");
    check("地址为 Apt. 3b，温度是4C。", "地址为|Apartment|three|B|,|温度是四摄氏度|.");
    check("新华路593弄，包括20幢楼。", "新华路五百九十三弄|,|包括二十幢楼|.");
    check("住宅共50棟，地上24層。", "住宅共五十棟|,|地上二十四層|.");
    check("Building 7A is on the left.", "Building|seven|A|is|on|the|left|.");
    check("储藏室23-D有空位。", "储藏室二十三|D|有空位|.");
    check("温控器设为25C。", "温控器设为二十五摄氏度|.");
    check("He is sitting in 26-A.", "He|is|sitting|in|twenty|six|A|.");
    check("请到12-A登机口。", "请到十二|A|登机口|.");
    check("家庭预算为¥30B。", "家庭预算为三百亿元|.");
    check("预算为$0.00025K。", "预算为零点二五美元|.");
    check("项目收入$1.2M。", "项目收入一百二十万美元|.");
    check("研发支出$1.2bn。", "研发支出十二亿美元|.");
    check("负债为-$30B。", "负债为负三百亿美元|.");
    check("售价从$12K到$30K。", "售价从一万二千美元到三万美元|.");
    check("我在Windows 11上运行Python 3.11。", "我在|Windows|十一上运行|Python|三点十一|.");
    check("iPhone 15 Pro。", "iPhone|十五|Pro|.");
    check("Q3季度报告", "Q|三季度报告");
    check("光照1000lux。", "光照一千勒克斯|.");
    check("The release is Windows 11。", "The|release|is|Windows|eleven|.");
    check("The version is 1.2。", "The|version|is|one|point|two|.");
    check("#A+B测试。", "井号|A|加|B|测试|.");
    check("房间的电压是24-V。", "房间的电压是二十四伏|.");
    check("先判断2-A的值。", "先判断二减|A|的值|.");
    check("这是3-D打印机。", "这是三|D|打印机|.");
    check("The battery for apartment 2-A is 24V.", "The|battery|for|apartment|two|A|is|twenty|four|volts|.");
    check("Unit 4-D draws 3A.", "Unit|four|D|draws|three|amps|.");
    check("We have 3D printers.", "We|have|three|D|printers|.");
    check("We waited 3D.", "We|waited|three|days|.");
    check("Wait 2 D before 3 D printing.", "Wait|two|days|before|three|D|printing|.");
    check("Room 2 . 5 minutes left.", "Room|two|.|five|minutes|left|.");
    check("The average was 3 . 05 miles.", "The|average|was|three|point|zero|five|miles|.");
    check("The bill was $5 . 10 people left.", "The|bill|was|five|dollars|.|ten|people|left|.");
    check("The reading was 3 . 4 . 5 volts.", "The|reading|was|three|.|four|.|five|volts|.");
    check("In 2024 . 5 people left.", "In|twenty|twenty|four|.|five|people|left|.");
    check("The toy takes 3 D batteries.", "The|toy|takes|three|D|batteries|.");
    check("The model lasts 3 D.", "The|model|lasts|three|days|.");
    check("The 3 D printer draws 4 A.", "The|three|D|printer|draws|four|amps|.");
    require(normalized("1,000,000,000,000,001", TextLocale::english) == "one|quadrillion|and|one",
            "padded final group is a number");
    check("This unit has 2A output.", "This|unit|has|two|amps|output|.");
    check("The block size is 2B.", "The|block|size|is|two|bytes|.");
    check("Set the voltage in this unit to 24-V.", "Set|the|voltage|in|this|unit|to|twenty|four|volts|.");
    check("Read pp. 40 - 42.", "Read|P|P|forty|to|forty|two|.");
    check("Biology 38 . 2 ( 2009 ) : 356 - 364 .",
          "Biology|thirty|eight|point|two|two|thousand|nine|,|three|hundred|fifty|six|to|three|hundred|sixty|four|.");
    check("The BBC broadcasts on TV in the UK.", "The|B|B|C|broadcasts|on|T|V|in|the|U|K|.");
    check("Building 12V chargers is expensive.", "Building|twelve|volts|chargers|is|expensive|.");
    check("Building 12m of cable.", "Building|twelve|meters|of|cable|.");
    check("He lived at 1026 North Beckley.", "He|lived|at|ten|twenty|six|North|Beckley|.");
    check("She arrived at 1026 North Beckley Avenue.",
          "She|arrived|at|ten|twenty|six|North|Beckley|Avenue|.");
    check("We counted 1026 North American visitors.",
          "We|counted|one|thousand|twenty|six|North|American|visitors|.");
    check("The office is at 456 Elm Avenue, Suite 200.",
          "The|office|is|at|four|five|six|Elm|Avenue|,|Suite|two|hundred|.");
    check("The facility is at 404 Northwest Ave, Unit 9.",
          "The|facility|is|at|four|zero|four|Northwest|Avenue|,|Unit|nine|.");
    check("The case was filed under No. 2023-CV-1234.",
          "The|case|was|filed|under|number|twenty|twenty|three|dash|C|V|dash|one|two|three|four|.");
    check("The judgment is Case No. 1:22-cv-00123.",
          "The|judgment|is|Case|number|one|colon|twenty|two|dash|C|V|dash|zero|zero|one|two|three|.");
    check("See Commission Exhibit No. 133-B.",
          "See|Commission|Exhibit|number|one|thirty|three|B|.");
    check("See Exhibit #133-A or Fig. 120–B.",
          "See|Exhibit|one|thirty|three|A|or|figure|one|hundred|twenty|B|.");
    check("Tax form 1040-A is ready.", "Tax|form|one|thousand|forty|A|is|ready|.");
    check("See Attachment 007-K.", "See|Attachment|zero|zero|seven|K|.");
    check("Case number 12-C is closed.", "Case|number|twelve|C|is|closed|.");
    check("The breaker is rated at 12-A.", "The|breaker|is|rated|at|twelve|amps|.");
    check("In this case, 12-A breakers are enough.", "In|this|case|,|twelve|amp|breakers|are|enough|.");
    check("Use a 24-V power supply.", "Use|a|twenty|four|volt|power|supply|.");
    check("The regulation is 15 CFR Part 12.", "The|regulation|is|fifteen|C|F|R|Part|twelve|.");
    check("The statute is codified as 42 U.S.C. § 1983.",
          "The|statute|is|codified|as|forty|two|U|S|C|section|nineteen|eighty|three|.");
    check("第2023-05-01号令。", "第二零二三杠零五杠零一号令|.");
    check("根据第13/2020号法律。", "根据第十三斜杠二零二零号法律|.");
    check("发布时间是2023-05-01。", "发布时间是二零二三年五月一日|.");
    check("It took 13m 5s.", "It|took|thirteen|minutes|five|seconds|.");
    check("You have 1642 in England and 1789 in France; you have in England 1649, and in France 1793.",
          "You|have|sixteen|forty|two|in|England|and|seventeen|eighty|nine|in|France|.|you|have|in|England|sixteen|forty|nine|,|and|in|France|seventeen|ninety|three|.");
    check("They had 1642 in England and 1789 in France.",
          "They|had|one|thousand|six|hundred|forty|two|in|England|and|one|thousand|seven|hundred|eighty|nine|in|France|.");
    check("The sales were 1455 in Spain and 1456 in Portugal; then in Spain 1457, and in Portugal 1458.",
          "The|sales|were|one|thousand|four|hundred|fifty|five|in|Spain|and|one|thousand|four|hundred|fifty|six|in|Portugal|.|then|in|Spain|one|thousand|four|hundred|fifty|seven|,|and|in|Portugal|one|thousand|four|hundred|fifty|eight|.");
    check("The Spanish Minister in 1778 offered eight hundred for it.",
          "The|Spanish|Minister|in|seventeen|seventy|eight|offered|eight|hundred|for|it|.");
    check("They fell upon the settlements in 1637 only to meet with punishment.",
          "They|fell|upon|the|settlements|in|sixteen|thirty|seven|only|to|meet|with|punishment|.");
    check("It had been wrested by their fathers in 1381.",
          "It|had|been|wrested|by|their|fathers|in|thirteen|eighty|one|.");
    check("Historical map of the United States in 1854 showing the changes.",
          "Historical|map|of|the|United|States|in|eighteen|fifty|four|showing|the|changes|.");
    check("In 1872 considerable unrest having developed, they held a convention.",
          "In|eighteen|seventy|two|considerable|unrest|having|developed|,|they|held|a|convention|.");
    check("The prisoners were committed by them to Newgate between 1797 and 1808,",
          "The|prisoners|were|committed|by|them|to|Newgate|between|seventeen|ninety|seven|and|eighteen|oh|eight|,");
    check("The books cost between 1797 and 1808 dollars.",
          "The|books|cost|between|one|thousand|seven|hundred|ninety|seven|and|one|thousand|eight|hundred|eight|dollars|.");
    check("After 1812 it changed functions with the chapel yard.",
          "After|eighteen|twelve|it|changed|functions|with|the|chapel|yard|.");
    check("There were about 1850 application forms.",
          "There|were|about|one|thousand|eight|hundred|fifty|application|forms|.");
    check("The 1964 to 65 budget request was submitted in November 1963.",
          "The|nineteen|sixty|four|to|sixty|five|budget|request|was|submitted|in|november|nineteen|sixty|three|.");
    check("The act became law in 1823 to 4.", "The|act|became|law|in|eighteen|twenty|three|to|four|.");
    check("An epidemic began in the kingdom about 1848 to 9.",
          "An|epidemic|began|in|the|kingdom|about|eighteen|forty|eight|to|nine|.");
    check("Fiscal year 1999 to 00.", "Fiscal|year|nineteen|ninety|nine|to|two|thousand|.");
    check("The system was updated in 1848 to 9.",
          "The|system|was|updated|in|one|thousand|eight|hundred|forty|eight|to|nine|.");
    check("Turn 1848 to 9 degrees.", "Turn|one|thousand|eight|hundred|forty|eight|to|nine|degrees|.");
    check("An A-1 snatcher.", "An|A|one|snatcher|.");
    check("Tier B-02.", "Tier|B|zero|two|.");
    check("Calculate A-1.", "Calculate|A|minus|one|.");
    check("Fiscal year 1963.", "Fiscal|year|nineteen|sixty|three|.");
    check("It opened in 1970 and holds 5400 people.",
          "It|opened|in|nineteen|seventy|and|holds|five|thousand|four|hundred|people|.");
    check("She was commissioned as a judge in 1941 and moved abroad.",
          "She|was|commissioned|as|a|judge|in|nineteen|forty|one|and|moved|abroad|.");
    check("The results were presented to 1919 applicants.",
          "The|results|were|presented|to|one|thousand|nine|hundred|nineteen|applicants|.");
    check("A committee of 1852 was convened.",
          "A|committee|of|one|thousand|eight|hundred|fifty|two|was|convened|.");
    check("The first week of 1852 inspections was reviewed.",
          "The|first|week|of|one|thousand|eight|hundred|fifty|two|inspections|was|reviewed|.");
    check("The first week of 1852 was cold.", "The|first|week|of|eighteen|fifty|two|was|cold|.");
    check("The criminals, who in 1788 were executed, were buried later.",
          "The|criminals|,|who|in|seventeen|eighty|eight|were|executed|,|were|buried|later|.");
    check("In 1850 Sir George Grey brought forward a new motion.",
          "In|eighteen|fifty|Sir|George|Grey|brought|forward|a|new|motion|.");
    const auto mandarin = frontend.prepare("重新连接。", true);
    const auto english = frontend.prepare("Hello world. It is a zenvorplex.", true);
    const auto bilingual = frontend.prepare("AirPods已连接，温度26.5度。", true);
    require(has_marker(mandarin, 405) && !has_marker(mandarin, 406), "Mandarin marker");
    require(has_marker(english, 406) && !has_marker(english, 405), "English marker");
    require(has_marker(bilingual, 405) && has_marker(bilingual, 406), "mixed language markers");
    const auto same_pronunciation = [&](std::string_view text, std::string_view reference) {
        const auto actual = frontend.prepare(text, true);
        const auto expected = frontend.prepare(reference, true);
        return actual.size() == expected.size() &&
            std::equal(actual.begin(), actual.end(), expected.begin(), [](const auto& left, const auto& right) {
                return left.phones.ids == right.phones.ids && left.phones.stress == right.phones.stress &&
                    std::string_view(left.boundary) == right.boundary;
            });
    };
    require(same_pronunciation("我们的tts和ASR。", "我们的T T S和A S R。"), "mixed technical initialisms");
    require(same_pronunciation("OpenAI", "Open A I"), "company with an initialism");
    require(same_pronunciation("ChatGPT", "Chat G P T"), "name with an initialism");
    require(same_pronunciation("今天是 2026 年 12 月 28 日，您的订单金额是 128.50 元。",
                               "今天是二零二六年十二月二十八日，您的订单金额是一百二十八元五角。"),
            "date and amount at the acoustic boundary");
    require(same_pronunciation("[HH AH0 L OW1]", "hello"), "ARPAbet pronunciation");
    require(same_pronunciation("[həˈloʊ]", "hello"), "IPA pronunciation");
    require(same_pronunciation("Hello [W ER1 L D]!", "Hello world!"), "mixed text and ARPAbet");
    require(same_pronunciation("[həˈloʊ ˈwɝld!]", "Hello world!"), "IPA word and sentence boundaries");
    require(!same_pronunciation("[HH AH0 L OW2]", "hello"), "secondary stress must survive");
    require(same_pronunciation("**請撥打119**。", "请拨打119。"), "read traditional telephone instructions");
    require(same_pronunciation("寶貝。", "宝贝。"), "read a traditional word");
    require(same_pronunciation("鿽寶貝。", "宝贝。"), "an unknown glyph must not abort the following speech");
    require(same_pronunciation("込寶貝。", "宝贝。"), "the unknown-pronunciation sentinel must not abort speech");
    const auto past = frontend.prepare("I read the book yesterday.", true);
    const auto present = frontend.prepare("I read the book every day.", true);
    require(past.front().phones.ids.size() > 5 && present.front().phones.ids.size() > 5, "missing pronunciation");
    require(past.front().phones.ids[5] != present.front().phones.ids[5], "present and past read should differ");
    const spx_tts::EnglishFrontend english_phones(dictionary, network);
    const auto weak_to = english_phones.pronounce({"seven", "to", "nine"}, 1);
    const auto numeral = english_phones.pronounce({"seven", "two", "nine"}, 1);
    require(!weak_to.ids.empty() && weak_to.ids != numeral.ids, "distinguish a range from a digit sequence");
    require(english_phones.pronounce({"A", "ticket"}, 0).ids !=
            english_phones.pronounce({"A", "B"}, 0).ids, "distinguish an article from a letter name");
    require(english_phones.pronounce({"the", "apple"}, 0).ids !=
            english_phones.pronounce({"the", "tree"}, 0).ids, "article before a vowel");
    auto spelled_am = english_phones.pronounce({"A"}, 0).ids;
    const auto letter_m = english_phones.pronounce({"M"}, 0).ids;
    spelled_am.insert(spelled_am.end(), letter_m.begin(), letter_m.end());
    require(english_phones.pronounce({"four", "AM"}, 1).ids == spelled_am, "spell the meridiem after a clock reading");
    require(english_phones.pronounce({"I", "AM"}, 1).ids ==
            english_phones.pronounce({"I", "am"}, 1).ids, "preserve capitalized am as a verb");
    auto spelled_ad = english_phones.pronounce({"A"}, 0).ids;
    const auto letter_d = english_phones.pronounce({"D"}, 0).ids;
    spelled_ad.insert(spelled_ad.end(), letter_d.begin(), letter_d.end());
    require(english_phones.pronounce({"forty", "AD"}, 1).ids == spelled_ad, "spell the era marker after the year");
    const auto letters = [&](std::string_view text) {
        std::vector<unsigned> ids;
        for (char c : text) {
            const auto next = english_phones.pronounce({std::string(1, c)}, 0).ids;
            ids.insert(ids.end(), next.begin(), next.end());
        }
        return ids;
    };
    for (const auto suffix : {"TH", "ST", "ND", "RD"})
        require(english_phones.pronounce({"eleven", suffix}, 1).ids == letters(suffix),
                "literal numeric suffix must preserve both letter names");
    const auto plus_suffix = [&](std::vector<unsigned> stem, std::string_view sample, size_t length) {
        const auto example = english_phones.pronounce({std::string(sample)}, 0).ids;
        stem.insert(stem.end(), example.end() - length, example.end());
        return stem;
    };
    require(english_phones.pronounce({"FBI"}, 0).ids == letters("FBI"), "spell FBI");
    require(english_phones.pronounce({"USA"}, 0).ids == letters("USA"), "spell USA");
    require(english_phones.pronounce({"NFL"}, 0).ids == letters("NFL"), "spell NFL");
    require(english_phones.pronounce({"UN"}, 0).ids == letters("UN"), "spell United Nations");
    require(english_phones.pronounce({"device", "ID"}, 1).ids == letters("ID"), "spell the device identifier");
    require(english_phones.pronounce({"the", "US", "government"}, 1).ids == letters("US"), "spell the country name");
    require(english_phones.pronounce({"tell", "US", "now"}, 1).ids ==
            english_phones.pronounce({"tell", "us", "now"}, 1).ids, "preserve the emphasized pronoun");
    require(english_phones.pronounce({"called", "US", "based"}, 1).ids ==
            english_phones.pronounce({"called", "us", "based"}, 1).ids, "preserve the pronoun before based");
    require(english_phones.pronounce({"PDFs"}, 0).ids == plus_suffix(letters("PDF"), "cats", 1),
            "spell the initialism and pronounce its voiceless plural");
    require(english_phones.pronounce({"PDF's"}, 0).ids == plus_suffix(letters("PDF"), "cats", 1),
            "spell the initialism and pronounce its possessive");
    require(english_phones.pronounce({"IDs"}, 0).ids == plus_suffix(letters("ID"), "dogs", 1),
            "pronounce the initialism's voiced plural");
    auto syllabic_plural = plus_suffix(letters("OS"), "buses", 2);
    const auto oses = english_phones.pronounce({"OSes"}, 0).ids;
    const bool schwa_plural = oses == syllabic_plural;
    syllabic_plural[syllabic_plural.size() - 2] = english_phones.pronounce({"it"}, 0).ids.front();
    require(schwa_plural || oses == syllabic_plural, "pronounce the initialism's syllabic plural");
    require(english_phones.pronounce({"NATO's"}, 0).ids ==
            plus_suffix(english_phones.pronounce({"NATO"}, 0).ids, "dogs", 1),
            "preserve the lexical pronunciation of acronyms that are read as words");
    for (const auto& [stem, example, length] : {
             std::tuple{"Nietzsche", "dogs", 1}, std::tuple{"Siobhan", "dogs", 1},
             std::tuple{"Mozart", "cats", 1}, std::tuple{"Matisse", "buses", 2}}) {
        const auto base = english_phones.pronounce({stem}, 0);
        const auto possessive = english_phones.pronounce({std::string(stem) + "'s"}, 0);
        require(possessive.ids == plus_suffix(base.ids, example, length),
                "preserve the stem and pronounce an out-of-dictionary possessive");
        require(std::equal(base.stress.begin(), base.stress.end(), possessive.stress.begin()),
                "preserve the stem's stress when adding a possessive");
    }
    require(!frontend.prepare("按 1：1 混合，比分 10：10。倒计时10：10，上午10：10提醒。", false).empty(), "numeric clauses");
    require(!frontend.prepare("电话138-0013-8000。付款￥12.50。8×9≠70，12÷4≤3。", false).empty(), "spoken symbols and units");
    const auto mixed = frontend.prepare(mixed_question, false);
    require(mixed.size() >= 6 && has_marker(mixed, 405) && !has_marker(mixed, 406), "mixed Mandarin measurements and question");
    require(has_marker(mixed, 7), "question punctuation in acoustic input");
    const auto mixed_time = frontend.prepare(time_and_phones, false);
    require(has_marker(mixed_time, 405) && has_marker(mixed_time, 406), "mixed time, phone and unit input at acoustic boundary");
    require(!frontend.prepare(daily_units, false).empty(), "everyday units at acoustic boundary");
    require(!frontend.prepare(unicode_units, false).empty(), "Unicode units at acoustic boundary");
    const auto ambiguous_units = frontend.prepare(unit_context, false);
    require(has_marker(ambiguous_units, 405) && has_marker(ambiguous_units, 406), "bilingual unit disambiguation at acoustic boundary");
    std::cout << "Mandarin, English, mixed, numeric normalization and English OOV checks passed\n";
}
