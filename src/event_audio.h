#pragma once
#include <algorithm>
#include <iterator>
#include <string_view>

namespace ObsPlus {

// Script identifiers for TFR 1.0.9.1c. Some effects have different GUI keys and
// window names. Two windows share the Eurasian war sound. Allow wins for both.
struct EventAudioLink {
    std::string_view effect;
    const char* gui;
    const char* alias = nullptr;
};

inline constexpr EventAudioLink kTfrAudioLinks[] = {
    { "brat_dva_super", "gro_brat_dva", "brat_dva_super_event" },
    { "kiryu_super", "gro_kiryu", "kiryu_super_event" },
    { "north_korean_civil_war", "north_korea_civil_war_super_event" },
    { "paradise_incident", nullptr },
    { "san_andreas_super", "gro_san_andreas", "san_andreas_super_event" },
    { "tfr_american_iranian_war", "usa_american_iranian_war_super_event" },
    { "tfr_se_a_new_america", "nsm_victory_hardliners_super_event" },
    { "tfr_se_a_new_order", "nsm_victory_reformists_super_event" },
    { "tfr_se_alikhanov_victory", "alikhanov_victory_super_event" },
    { "tfr_se_american_anarchy", "apa_victory_anarchists_super_event" },
    { "tfr_se_american_caligula", "usa_victory_caligula_super_event" },
    { "tfr_se_arab_world", "hrl_arab_world_super_event" },
    { "tfr_se_bloomberg_sweep", "usa_bloomberg_sweep_super_event" },
    { "tfr_se_centrist_victory", "prc_centrist_victory_super_event" },
    { "tfr_se_champion", "usa_civil_war_trump_victory_super_event" },
    { "tfr_se_chinese_empire", "prc_chinese_empire_super_event" },
    { "tfr_se_communist_victory", "ger_second_nato_war_communist_victory_super_event" },
    { "tfr_se_cultural_revolution", "apa_victory_jacobins_super_event" },
    { "tfr_se_day_x", "ger_day_x_super_event" },
    { "tfr_se_dugin_eurasian_victory", "eurasian_victory_super_event" },
    { "tfr_se_eurasian_chinese_war", "eurasian_chinese_war_super_event", "sov_30_days_war_super_event" },
    { "tfr_se_european_war_cprf", "european_war_super_event" },
    { "tfr_se_fascist_victory", "ger_second_nato_war_fascist_victory_super_event" },
    { "tfr_se_gaw", "prc_great_asian_war_super_event" },
    { "tfr_se_germany_third_european_war", "ger_third_european_war_super_event" },
    { "tfr_se_gma_victory", "gma_victory_super_event", "gma_victory" },
    { "tfr_se_gunther_victory", "ger_gunther_victory_super_event" },
    { "tfr_se_gunther_war", "ger_gunther_war_super_event" },
    { "tfr_se_hail_to_the_chief", "usa_civil_war_joe_biden_victory_super_event" },
    { "tfr_se_hillary_clinton_presidency", "usa_hillary_presidency_super_event" },
    { "tfr_se_invasion_of_taiwan", "prc_invasion_of_taiwan_super_event" },
    { "tfr_se_japan_civil_war", "jap_japanese_civil_war_super_event" },
    { "tfr_se_juche_germany", "ger_juche_germany_super_event" },
    { "tfr_se_kingdom_of_god", "atw_victory_christian_awd_super_event" },
    { "tfr_se_ldpr_victory_nato_war", "sov_ldpr_victory_super_event" },
    { "tfr_se_loji_victory", "prc_loji_victory_super_event" },
    { "tfr_se_maga_king", "maga_king_super_event" },
    { "tfr_se_medvedev_victory_2", "sov_medvedev_nato_victory_2_super_event" },
    { "tfr_se_nafo_victory", "ger_second_nato_war_nafo_victory_super_event" },
    { "tfr_se_nato_victory", "ger_nato_victory_super_event" },
    { "tfr_se_nato_victory_2", "bel_eu_victory_super_event" },
    { "tfr_se_navalny_victory", "navalny_victory_super_event" },
    { "tfr_se_navalny_war", "navalny_war_super_event" },
    { "tfr_se_neosocialist_apla", "apa_victory_neosocialists_super_event" },
    { "tfr_se_new_left_victory", "prc_new_left_victory_super_event" },
    { "tfr_se_nine_angels", "atw_nine_angels_coup" },
    { "tfr_se_nss", "usa_victory_nss_super_event" },
    { "tfr_se_old_guard_confederacy", "los_confederacy_old_guard_super_event" },
    { "tfr_se_patriot_front", "ptf_rousseau_victory" },
    { "tfr_se_pdto_victory", "jap_pdto_victory_super_event" },
    { "tfr_se_populist_confederacy", "los_confederacy_populists_super_event" },
    { "tfr_se_red_dawn", "apa_victory_moderates_super_event" },
    { "tfr_se_reformist_victory", "prc_reformist_victory_super_event" },
    { "tfr_se_revanchist_victory", "prc_revanchist_victory_super_event" },
    { "tfr_se_sahara_expansion", "cha_sahara_expansion_super_event", "cha_sahara_expansion" },
    { "tfr_se_saudi_civil_war", "sau_civil_war_super_event" },
    { "tfr_se_schwab_victory", "ger_schwab_victory_super_event" },
    { "tfr_se_second_american_civil_war", "usa_civil_war_super_event" },
    { "tfr_se_second_nato_war_alikhanov", "alikhanov_war_super_event" },
    { "tfr_se_second_nato_war_communist", "ger_second_nato_war_communist_super_event" },
    { "tfr_se_second_nato_war_fascist", "ger_second_nato_war_fascist_super_event" },
    { "tfr_se_second_nato_war_nafo", "ger_second_nato_war_nafo_super_event" },
    { "tfr_se_soviet_victory_in_second_war", "sov_soviet_nato_victory_2_super_event" },
    { "tfr_se_soviet_victory_new_guard", "sov_soviet_nato_victory_super_event" },
    { "tfr_se_soviet_victory_old_guard", "sov_soviet_nato_victory_super_event" },
    { "tfr_se_the_last_war", "atw_the_final_solution_super_event" },
    { "tfr_se_third_american_civil_war", "usb_third_american_civil_war_super_event" },
    { "tfr_se_third_term", "usa_trump_third_term_super_event" },
    { "tfr_se_thirdeuropeanwar_junta", "faf_third_european_war_super_event_junta" },
    { "tfr_se_thirdeuropeanwar_lafayette", "faf_third_european_war_super_event" },
    { "tfr_se_thirdeuropeanwar_latinempire", "faf_third_european_war_super_event_bardella" },
    { "tfr_se_thirdeuropeanwar_leduc", "faf_third_european_war_super_event_benedetti" },
    { "tfr_se_thirdeuropeanwar_monarchist", "faf_third_european_war_super_event_monarchist" },
    { "tfr_se_thirdeuropeanwar_napoleon", "faf_third_european_war_super_event_napoleon" },
    { "tfr_se_thirdeuropeanwar_republic", "faf_third_european_war_super_event_republic" },
    { "tfr_se_under_siege", "atw_victory_accelerationists_super_event" },
    { "tfr_se_united_victory", "sov_ur_victory_super_event" },
    { "tfr_se_wagner_victory", "wagner_victory_super_event" },
    { "tfr_se_wagner_war", "wagner_war_super_event" },
    { "tfr_se_xi_imper_won", "prc_xi_imper_super_event" },
    { "tfr_se_yugoslav_formation_titoist", "ser_formation_yugoslavia_super_event" },
    { "tfr_se_zhir_second_war_victory", "zhir_second_victory_super_event" },
};

inline const EventAudioLink* FindTfrAudio(std::string_view effect) {
    const auto end = std::end(kTfrAudioLinks);
    const auto it = std::lower_bound(std::begin(kTfrAudioLinks), end, effect,
        [](const EventAudioLink& link, std::string_view name) { return link.effect < name; });
    return it != end && it->effect == effect ? it : nullptr;
}

}
