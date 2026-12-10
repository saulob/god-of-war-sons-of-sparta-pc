// Brazilian Portuguese text of the trophy notification: the card, the launcher's settings and the preview. Shared by the
// launcher and the game overlay, which choose the language themselves.
#pragma once

#include <string_view>

namespace sos::trophies::notice {

inline const char* PortugueseText(std::string_view text) {
    struct Entry {
        std::string_view english;
        const char* portuguese;
    };
    static constexpr Entry kEntries[] = {
        {"Trophy earned!", "Troféu conquistado!"},
        {"Platinum", "Platina"},
        {"Gold", "Ouro"},
        {"Silver", "Prata"},
        {"Bronze", "Bronze"},
        {"Platinum Trophy (Preview)", "Troféu de Platina (Prévia)"},
        {"Gold Trophy (Preview)", "Troféu de Ouro (Prévia)"},
        {"Silver Trophy (Preview)", "Troféu de Prata (Prévia)"},
        {"Bronze Trophy (Preview)", "Troféu de Bronze (Prévia)"},
        {"Trophy Notifications", "Notificações de troféus"},
        {"Shows a notification with the trophy's icon, name and grade while you play, when you earn one.",
         "Mostra uma notificação com o ícone, o nome e a categoria do troféu durante o jogo, quando você conquista um."},
        {"Notification Position", "Posição da notificação"},
        {"The corner or edge of the screen where trophy notifications appear.",
         "O canto ou a borda da tela onde as notificações de troféus aparecem."},
        {"Top Right", "Superior direito"},
        {"Top Left", "Superior esquerdo"},
        {"Top Center", "Superior central"},
        {"Bottom Right", "Inferior direito"},
        {"Bottom Left", "Inferior esquerdo"},
        {"Bottom Center", "Inferior central"},
        {"Notification Duration", "Duração da notificação"},
        {"How long each notification stays on screen, including its animation.",
         "Quanto tempo cada notificação fica na tela, incluindo a animação."},
        {"Notification Size", "Tamanho da notificação"},
        {"The size of trophy notifications.", "O tamanho das notificações de troféus."},
        {"Notification Sound", "Som da notificação"},
        {"Plays a short chime when a trophy notification appears.",
         "Toca um breve sinal sonoro quando uma notificação de troféu aparece."},
        {"Notification Volume", "Volume da notificação"},
        {"The chime's volume, separate from the game's own volume.", "O volume do sinal sonoro, separado do volume do jogo."},
        {"Preview Notification", "Pré-visualizar notificação"},
        {"Shows a sample notification and its sound here. Nothing is unlocked or saved, and trophy progress is never read.",
         "Mostra aqui uma notificação de exemplo e seu som. Nada é desbloqueado ou salvo, e o progresso dos troféus nunca é lido."},
        {"All Four", "Os quatro"},
        {"Restore Defaults", "Restaurar padrões"},
        {"Puts the trophy notification settings back to their defaults.",
         "Restaura as configurações de notificação de troféus aos padrões."},
        {"Put the trophy notification settings back to their defaults?",
         "Restaurar as configurações de notificação de troféus aos padrões?"},
        {"Restore", "Restaurar"},
        {"Trophy notification settings restored.", "Configurações de notificação de troféus restauradas."},
    };
    for (const Entry& entry : kEntries) {
        if (entry.english == text) {
            return entry.portuguese;
        }
    }
    return nullptr;
}

} // namespace sos::trophies::notice
