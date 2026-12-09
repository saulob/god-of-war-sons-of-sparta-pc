#include <cmath>
#include <cstdio>
#include <string>

#include "sos_online_menu.h"

namespace menu = sos::online_menu;

namespace {
int checks, failures;

void Check(bool ok, const char* description) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("[fail] %s\n", description);
    }
}

void RowTests() {
    menu::RowList rows;
    rows.Set({true, false, true});
    Check(rows.selected() == 0, "the first usable row is selected");
    rows.Move(1);
    Check(rows.selected() == 2, "moving down skips a row that cannot be chosen");
    rows.Move(1);
    Check(rows.selected() == 2, "moving past the last row stops there");
    rows.Move(-1);
    Check(rows.selected() == 0, "moving up skips it too");
    rows.Move(-1);
    Check(rows.selected() == 0, "moving above the first row stops there");

    menu::Frame frame;
    frame.hover = 1;
    Check(rows.Apply(frame).command == menu::Command::None && rows.selected() == 0, "hovering a disabled row does nothing");
    frame.hover = 2;
    Check(rows.Apply(frame).command == menu::Command::None && rows.selected() == 2, "hovering a usable row selects it");

    frame = {};
    frame.click = 1;
    Check(rows.Apply(frame).command == menu::Command::None && rows.selected() == 2, "clicking a disabled row does nothing");
    frame.click = 0;
    const menu::Result clicked = rows.Apply(frame);
    Check(clicked.command == menu::Command::Activate && clicked.row == 0 && rows.selected() == 0,
          "clicking a usable row selects and activates it");

    frame = {};
    frame.activate = true;
    Check(rows.Apply(frame).row == 0, "confirm activates the selected row");
    frame = {};
    frame.close = true;
    frame.activate = true;
    Check(rows.Apply(frame).command == menu::Command::Close, "close wins over a confirm in the same frame");
    frame = {};
    frame.move = 1;
    frame.activate = true;
    Check(rows.Apply(frame).row == 2, "a move applies before the confirm of the same frame");

    menu::RowList none;
    none.Set({});
    frame = {};
    frame.activate = true;
    Check(none.Apply(frame).command == menu::Command::None, "an empty list activates nothing");
    frame.close = true;
    Check(none.Apply(frame).command == menu::Command::Close, "an empty list can still be closed");

    menu::RowList kept;
    kept.Set({true, true, true});
    kept.Move(1);
    kept.Set({true, true, true});
    Check(kept.selected() == 1, "the selection survives a refresh of the same rows");
    kept.Set({true, false, true});
    Check(kept.selected() == 0, "the selection moves off a row that stopped being usable");
}

void InviteTests() {
    menu::InviteTracker tracker;
    Check(tracker.NextToPresent({}).empty(), "nothing is presented without an invitation");
    Check(tracker.NextToPresent({"a"}) == "a", "a new invitation is presented");
    Check(tracker.NextToPresent({"a"}).empty(), "the same invitation is never presented again while it is pending");
    Check(tracker.NextToPresent({"a", "b"}) == "b", "the next invitation is presented once its turn comes");
    Check(tracker.NextToPresent({"a", "b"}).empty(), "both stay presented");
    Check(tracker.Answer("a") && !tracker.Answer("a") && !tracker.Answer("a"), "an invitation is answered exactly once");
    Check(tracker.Answered("a") && !tracker.Answered("b"), "answers are remembered per invitation");
    Check(!tracker.Answer(""), "an empty identity is never answered");
    for (int i = 0; i < 200; ++i) tracker.NextToPresent({"x" + std::to_string(i)});
    Check(tracker.NextToPresent({"x199"}).empty(), "recent invitations stay remembered");
    Check(tracker.NextToPresent({"fresh"}) == "fresh", "memory stays bounded and a fresh invitation still presents");
}

void WaitTests() {
    menu::GuestWait wait;
    wait.Update(false);
    Check(!wait.tooltip && !wait.panel, "nothing shows while the host is not choosing challengers");
    wait.Update(true);
    Check(wait.tooltip && wait.panel, "the options open with the tooltip when the wait starts");
    wait.Dismiss();
    wait.Update(true);
    Check(wait.tooltip && !wait.panel, "dismissed options stay closed while the wait continues");
    wait.Reopen();
    Check(wait.panel, "the options reopen on request");
    wait.Dismiss();
    wait.Update(false);
    Check(!wait.tooltip && !wait.panel && !wait.offered, "everything clears when the host starts the challenge");
    wait.Reopen();
    Check(!wait.panel, "the options cannot reopen outside a wait");
    wait.Update(true);
    Check(wait.panel, "a later wait offers the options again");
}

void DepartureTests() {
    menu::DepartureNotice notice;
    Check(!notice.visible(), "no notice before a departure");
    notice.Observe(0);
    Check(!notice.visible(), "an empty record shows nothing");
    notice.Observe(1);
    Check(notice.visible() && notice.id() == 1, "a departure shows its notice");
    notice.Observe(1);
    Check(notice.visible(), "observing it again changes nothing");
    notice.Acknowledge();
    Check(!notice.visible() && !notice.Unacknowledged(1), "acknowledging hides it for good");
    notice.Observe(1);
    Check(!notice.visible(), "the same departure never shows twice");
    notice.Observe(2);
    Check(notice.visible() && notice.id() == 2, "a later departure shows again");

    const auto left = menu::DepartureLines(menu::DepartureKind::Left, "SauloA");
    const auto lost = menu::DepartureLines(menu::DepartureKind::Lost, "SauloA");
    const auto ended = menu::DepartureLines(menu::DepartureKind::Ended, "SauloA");
    Check(left.line1 == "SauloA left the session" && left.line2 == "Your own game is back, and you can accept a new invitation" &&
              left.title == "SESSION ENDED",
          "a host that left on purpose ends the session without a connection failure");
    Check(lost.title == "HOST DISCONNECTED" && lost.line1.find("lost") != std::string::npos &&
              lost.line1.find("left") == std::string::npos,
          "a lost connection does not claim the host chose to leave");
    Check(ended.title == "SESSION ENDED" && ended.line1.find("ended") != std::string::npos,
          "an ended session is described as ended");
}

void HintTests() {
    const auto keyboard = menu::FooterHints(menu::Device::Keyboard, "Invite");
    Check(keyboard.size() == 3 && keyboard[0].Text() == "Up / Down  Select" && keyboard[1].Text() == "Enter  Invite" &&
              keyboard[2].Text() == "Esc  Close",
          "keyboard hints");
    const auto xbox = menu::FooterHints(menu::Device::Xbox, "Invite");
    Check(xbox[0].Text() == "D-pad Up / Down  Select" && xbox[1].Text() == "A  Invite" && xbox[2].Text() == "B  Close",
          "Xbox hints");
    const auto playstation = menu::FooterHints(menu::Device::PlayStation, "Invite");
    Check(playstation[1].Text() == "Cross  Invite" && playstation[2].Text() == "Circle  Close", "PlayStation hints");
    Check(menu::InviteHintText("Y", "F9") == "Y  Invite Friend  (F9)" &&
              menu::InviteHintText("Triangle", "F7") == "Triangle  Invite Friend  (F7)",
          "the Invite Friend hint names the controller button and the configured key");

    const auto measure = [](const std::string& text) { return float(text.size()) * 8.0f; };
    const float gap = 16.0f;
    const auto wide = menu::WrapHints(playstation, 2000.0f, gap, measure);
    Check(wide.size() == 1 && wide[0].size() == 3, "hints share one line when there is room");
    const auto narrow = menu::WrapHints(playstation, 260.0f, gap, measure);
    size_t listed = 0;
    for (const auto& line : narrow) listed += line.size();
    Check(narrow.size() > 1 && listed == 3, "hints wrap whole onto more lines when there is not room");
    const auto tiny = menu::WrapHints(playstation, 10.0f, gap, measure);
    Check(tiny.size() == 3, "a hint wider than the line still gets a line of its own");
}

void LayoutTests() {
    const menu::Rect window{0, 0, 2560, 1080};
    const menu::Rect picture{320, 0, 2240, 1080};
    Check(menu::ContentRect(window, {}).width() == 2560, "without a reported picture the whole window is the content");
    Check(menu::ContentRect(window, picture).x0 == 320, "a reported picture is the content");
    const menu::Rect off = menu::ContentRect(window, {-100, -50, 3000, 2000});
    Check(off.x0 == 0 && off.y0 == 0 && off.x1 == 2560 && off.y1 == 1080, "a picture reaching past the window is clipped to it");
    Check(menu::ContentRect(window, {3000, 0, 3100, 10}).width() == 2560, "a picture outside the window is ignored");

    for (const float em : {13.5f, 18.0f, 24.0f, 40.5f}) {
        for (const menu::Rect& area : {window, picture, menu::Rect{0, 0, 1280, 720}}) {
            const menu::Box box = menu::HintAboveTitle(area, em * 12.0f, em, em);
            const float centre = (box.rect.x0 + box.rect.x1) * 0.5f;
            Check(std::abs(centre - (area.x0 + area.x1) * 0.5f) < 0.01f, "the hint is centred horizontally over the picture");
            Check(box.rect.x0 >= area.x0 && box.rect.x1 <= area.x1 && box.rect.y0 >= area.y0, "the hint stays inside the picture");
            Check(box.rect.y1 <= area.y0 + area.height() * menu::kChallengersTitleTop, "the hint ends above the title");
        }
    }
    const menu::Box crowded = menu::HintAboveTitle({0, 0, 400, 200}, 900.0f, 20.0f, 18.0f);
    Check(crowded.rect.x0 >= 0 && crowded.rect.x1 <= 400 + 900, "a hint wider than the picture stays anchored to it");

    Check(menu::PanelWidth(100.0f, 18.0f, 1920.0f) == 18.0f * 18.0f, "a short dialog keeps its minimum width");
    Check(menu::PanelWidth(700.0f, 18.0f, 1920.0f) == 700.0f + 54.0f, "a dialog is as wide as its widest line plus padding");
    Check(menu::PanelWidth(5000.0f, 18.0f, 1000.0f) == 920.0f, "a dialog never takes more than its share of the picture");
}
} // namespace

int main() {
    RowTests();
    InviteTests();
    WaitTests();
    DepartureTests();
    HintTests();
    LayoutTests();
    std::printf("Online menu: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
