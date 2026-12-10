#include "localization/ui_text.h"

#include <atomic>

namespace sos {
namespace {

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
    if (text == kRevealFullMapLabel) return "Revelar mapa completo";
    if (text == kRevealFullMapHelp)
        return "Revela áreas não exploradas e marcadores do mapa, incluindo pontos de salvamento e templos, sem alterar seu progresso de exploração";
    if (text == "Pass Through Gates") return "Atravessar portões";
    if (text == "Pass through closed gates and supported barriers without disabling normal world collisions")
        return "Atravesse portões fechados e barreiras compatíveis sem desativar as colisões normais do cenário";
    if (text == "Super Armor") return "Super Armadura";
    if (text == "Take damage normally without knockback, hit stun or knockdown")
        return "Receba dano normalmente sem recuo, atordoamento ou derrubada";
    const ExtraTranslation extra = extra_translation.load(std::memory_order_relaxed);
    return extra ? extra(text) : nullptr;
}

} // namespace

void SetUiLocale(std::string_view language, std::string_view country) {
    brazilian_portuguese.store(language == "pt" && country == "BR", std::memory_order_relaxed);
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
    return english;
}

} // namespace sos
