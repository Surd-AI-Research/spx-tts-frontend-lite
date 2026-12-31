constexpr Affix kProductivePrefixes[]{
    {"electro", "\215\151\230\077\071\154\272"sv},
    {"pseudo", "\121\255\074\272"sv},
    {"micro", "\140\266\077\154\272"sv},
    {"macro", "\140\233\077\154\272"sv},
    {"ultra", "\236\151\071\154\201"sv},
    {"hyper", "\135\266\063\207"sv},
    {"super", "\121\255\063\207"sv},
    {"multi", "\140\236\151\071\220"sv},
    {"inter", "\217\143\071\207"sv},
    {"intra", "\217\143\071\154\201"sv},
    {"photo", "\105\274\071\272"sv},
    {"cyber", "\121\266\066\207"sv},
    {"semi", "\121\230\140\220"sv},
    {"anti", "\233\143\071\220"sv},
    {"mini", "\140\217\143\220"sv},
    {"auto", "\247\071\272"sv},
    {"post", "\063\274\121\071"sv},
    {"tele", "\071\230\151\201"sv},
    {"neo", "\143\220\272"sv},
    {"non", "\143\241\143"sv},
    {"pre", "\063\154\220"sv},
    {"eco", "\220\077\272"sv},
    {"bio", "\066\266\272"sv},
};
constexpr auto kS = "\121"sv;
constexpr auto kZ = "\124"sv;
constexpr auto kSchwaZ = "\215\124"sv;
constexpr auto kT = "\071"sv;
constexpr auto kD = "\074"sv;
constexpr auto kSchwaD = "\215\074"sv;
constexpr unsigned kSibilants[]{27,28,29,30,39,40};
constexpr unsigned kVoicelessPlural[]{17,19,21,23,25};
constexpr unsigned kVoicelessPast[]{17,21,23,25,27,29,39};
constexpr unsigned kDentalStops[]{20,19};

constexpr Affix kStressPreservingSuffixes[]{
    {"ing", "\x8d\x66"sv},
    {"ly", "\x69\x90"sv},
    {"ness", "\x63\x81\x51"sv},
    {"less", "\x69\x81\x51"sv},
    {"ful", "\x45\x81\x69"sv},
    {"ment", "\x60\x81\x63\x39"sv},
    {"er", "\x87"sv},
    {"est", "\x81\x51\x39"sv},
};
