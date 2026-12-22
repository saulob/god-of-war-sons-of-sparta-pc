#include "localization/ui_text.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sos {
namespace {

#include "pt_br_ui_text.inc"

bool DecodeUi(std::string_view escaped, std::string& out) {
    out.clear();
    out.reserve(escaped.size());
    for (size_t i = 0; i < escaped.size(); ++i) {
        if (escaped[i] != '\\') {
            out.push_back(escaped[i]);
            continue;
        }
        if (++i >= escaped.size()) return false;
        switch (escaped[i]) {
        case 'n': out.push_back('\n'); break;
        case 's': out.push_back(' '); break;
        case 't': out.push_back('\t'); break;
        case '\\': out.push_back('\\'); break;
        default: return false;
        }
    }
    return true;
}

const UiTextTable& PortugueseBrazilTable() {
    static const UiTextTable table = ParseUiTextTable(kPtBrUiTextTsv);
    return table;
}

const std::unordered_map<std::string_view, const std::string*>& PortugueseBrazilIndex() {
    static const auto index = [] {
        std::unordered_map<std::string_view, const std::string*> map;
        for (const UiTextRow& row : PortugueseBrazilTable().rows) map.emplace(row.english, &row.text);
        return map;
    }();
    return index;
}

const char* TableText(std::string_view english) {
    const auto& index = PortugueseBrazilIndex();
    const auto found = index.find(english);
    return found == index.end() ? nullptr : found->second->c_str();
}

// A row with one %s matches text built at runtime around a value.
struct ValueRow {
    std::string_view before, after, text_before, text_after;
};

const std::vector<ValueRow>& PortugueseBrazilValueRows() {
    static const auto rows = [] {
        constexpr std::string_view mark = "%s";
        std::vector<ValueRow> found;
        for (const UiTextRow& row : PortugueseBrazilTable().rows) {
            const std::string_view english = row.english, text = row.text;
            const size_t at = english.find(mark), text_at = text.find(mark);
            if (at != std::string_view::npos && at == english.rfind(mark) && text_at != std::string_view::npos &&
                text_at == text.rfind(mark)) {
                found.push_back({english.substr(0, at), english.substr(at + mark.size()), text.substr(0, text_at),
                                 text.substr(text_at + mark.size())});
            }
        }
        std::stable_sort(found.begin(), found.end(), [](const ValueRow& a, const ValueRow& b) {
            return a.before.size() + a.after.size() > b.before.size() + b.after.size();
        });
        return found;
    }();
    return rows;
}

std::atomic_bool brazilian_portuguese{false};
std::atomic<ExtraTranslation> extra_translation{nullptr};

const char* Translation(std::string_view text) {
    if (!brazilian_portuguese.load(std::memory_order_relaxed)) return nullptr;
    if (text == kSkipDialogueLabel) return "Pular diálogos";
    if (text == kSkipDialogueHelp)
        return "Pressione %s ou %s para pular diálogos falados e acelerar cenas compatíveis. Personalize os atalhos em "
               "Controles > Atalhos do port";
    if (text == kSkipDialogueButtonLabel) return "Pular diálogos (controle)";
    if (text == kPressButtonHelp) return "Pressione um botão...  (Voltar cancela)";
    if (text == kPortHotkeysHelp)
        return "Clique em um atalho e pressione a nova tecla ou botão do controle. Esc ou Voltar cancela.";
    if (text == kHotkeyTakenHelp) return "%s já é o atalho de %s. Escolha outra tecla.";
    if (text == kControllerShortcutsLabel) return "Atalhos do controle";
    if (text == kOnlineChordLabel) return "Menu online (controle)";
    if (text == kOnlineChordHelp)
        return "Segure os dois botões para abrir ou fechar o menu online durante o jogo. O jogo não recebe a combinação.";
    if (text == kChordTakenHelp) return "%s contém o botão de Pular diálogos. Escolha outra combinação.";
    if (text == kButtonTakenHelp) return "Esse botão faz parte da combinação do menu online (%s). Escolha outro.";
    if (text == "Triangle") return "Triângulo";
    if (text == "Preparing controller button icons") return "Preparando os ícones dos botões do controle";
    if (text == "This is a one-time setup.") return "Esta configuração é feita uma única vez.";
    if (text == kRevealFullMapLabel) return "Revelar mapa completo";
    if (text == kRevealFullMapHelp)
        return "Revela áreas não exploradas e marcadores do mapa, incluindo pontos de salvamento e templos, sem alterar seu progresso de exploração";
    if (text == "Pass Through Gates") return "Atravessar portões";
    if (text == "Pass through closed gates and supported barriers without disabling normal world collisions")
        return "Atravesse portões fechados e barreiras compatíveis sem desativar as colisões normais do cenário";
    if (text == "Super Armor") return "Super Armadura";
    if (text == "Take damage normally without knockback, hit stun or knockdown")
        return "Receba dano normalmente sem recuo, atordoamento ou derrubada";
    if (text == "On-screen Controller") return "Controle na tela";
    if (text == "Show virtual controls during gameplay, even when a physical controller is connected.")
        return "Mostra os controles virtuais durante o jogo, mesmo com um controle físico conectado.";
    if (text == "The On-screen Controller setting could not be saved.")
        return "Não foi possível salvar a opção Controle na tela.";
    if (text == "Show Settings Button") return "Mostrar botão de configurações";
    if (text == "The button at the top of the game screen that opens the game menu. When Off, the Android Back gesture or "
                "button opens it.")
        return "O botão no alto da tela do jogo que abre o menu do jogo. Desligado, o gesto ou o botão Voltar do Android o "
               "abre.";
    if (text == "The Show Settings Button setting could not be saved.")
        return "Não foi possível salvar a opção Mostrar botão de configurações.";
    if (const char* table = TableText(text)) return table;
    const ExtraTranslation extra = extra_translation.load(std::memory_order_relaxed);
    return extra ? extra(text) : nullptr;
}

} // namespace

bool UiLanguageIsPortuguese(std::string_view saved, std::string_view language, std::string_view country) {
    if (saved == kUiLanguagePortugueseBrazil) return true;
    return saved == kUiLanguageSystem && language == "pt" && country == "BR";
}

void SetUiLanguage(std::string_view saved, std::string_view language, std::string_view country) {
    brazilian_portuguese.store(UiLanguageIsPortuguese(saved, language, country), std::memory_order_relaxed);
}

bool UiPortuguese() {
    return brazilian_portuguese.load(std::memory_order_relaxed);
}

void SetUiLocale(std::string_view language, std::string_view country) {
    SetUiLanguage(kUiLanguageSystem, language, country);
}

void SetExtraTranslation(ExtraTranslation translation) {
    extra_translation.store(translation, std::memory_order_relaxed);
}

const char* Tr(const char* english) {
    if (english) {
        if (const char* translated = Translation(english)) return translated;
    }
    return english;
}

std::string Tr(const std::string& english) {
    if (const char* translated = Translation(english)) return translated;
    return english;
}

std::string TrValue(const std::string& english) {
    if (const char* translated = Translation(english)) return translated;
    if (!UiPortuguese()) return english;
    const std::string_view text = english;
    for (const ValueRow& row : PortugueseBrazilValueRows()) {
        if (text.size() > row.before.size() + row.after.size() && text.starts_with(row.before) && text.ends_with(row.after)) {
            const std::string_view value = text.substr(row.before.size(), text.size() - row.before.size() - row.after.size());
            return std::string(row.text_before).append(value).append(row.text_after);
        }
    }
    return english;
}

UiTextTable ParseUiTextTable(std::string_view tsv) {
    UiTextTable table;
    size_t start = 0;
    uint32_t number = 0;
    while (start < tsv.size()) {
        size_t end = tsv.find('\n', start);
        if (end == std::string_view::npos) end = tsv.size();
        const std::string_view line = tsv.substr(start, end - start);
        start = end + 1;
        ++number;
        if (line.empty()) continue;
        const size_t tab = line.find('\t');
        UiTextRow row;
        if (tab == std::string_view::npos || line.find('\t', tab + 1) != std::string_view::npos ||
            !DecodeUi(line.substr(0, tab), row.english) || !DecodeUi(line.substr(tab + 1), row.text)) {
            table.errors.push_back("row " + std::to_string(number) + ": expected english and text columns");
            continue;
        }
        if (row.english.empty() || row.text.empty()) {
            table.errors.push_back("row " + std::to_string(number) + ": empty english or text");
            continue;
        }
        table.rows.push_back(std::move(row));
    }
    return table;
}

const UiTextTable& PortugueseBrazilUiText() {
    return PortugueseBrazilTable();
}

} // namespace sos
