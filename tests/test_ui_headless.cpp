// Headless UI tests — specs/03_headless_ui_tests.md
//
// Dear ImGui needs a backend only to see a window and draw pixels. Given a context, a
// DisplaySize and a font atlas with a fake texture id, NewFrame/Render work with no
// platform or renderer attached, and widget state is observable. That is the whole trick;
// the fixture below is the entire harness.
//
// These assert STATE and DISPATCH, never appearance. Nothing here can tell you the app
// looks right — see the spec's C7 and NEVER sections.

#include <gtest/gtest.h>

#include <imgui.h>

#include <string>

#include "session/SessionState.hpp"
#include "ui/MainWindow.hpp"

using namespace magic;

namespace {

class HeadlessUi : public ::testing::Test {
protected:
    void SetUp() override {
        ctx_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 720);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;  // never touch imgui.ini from a test
        io.Fonts->AddFontDefault();
        unsigned char* pixels = nullptr;
        int w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
        io.Fonts->SetTexID(static_cast<ImTextureID>(static_cast<intptr_t>(1)));
    }

    void TearDown() override {
        ImGui::DestroyContext(ctx_);
        ctx_ = nullptr;
    }

    // One full frame through the real MainWindow.
    void frame(MainWindow& mw, SessionState& state, float dt = 1.0f / 60.0f) {
        ImGui::GetIO().DeltaTime = dt;
        ImGui::NewFrame();
        mw.render(state);
        ImGui::Render();
    }

    void frames(MainWindow& mw, SessionState& state, int n, float dt = 1.0f / 60.0f) {
        for (int i = 0; i < n; ++i) frame(mw, state, dt);
    }

    void press_key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        ImGui::GetIO().AddKeyEvent(key, false);
    }

    ImGuiContext* ctx_ = nullptr;
};

}  // namespace

// ── The harness itself ──────────────────────────────────────────────────────

TEST_F(HeadlessUi, RendersRealMainWindowWithoutABackend) {
    SessionState state;
    MainWindow mw;

    frames(mw, state, 3);

    // Draw data is produced, so widgets genuinely laid out rather than short-circuiting.
    const ImDrawData* dd = ImGui::GetDrawData();
    ASSERT_NE(dd, nullptr);
    EXPECT_TRUE(dd->Valid);
    EXPECT_GT(dd->TotalVtxCount, 0);
}

TEST_F(HeadlessUi, RepeatedFramesAreStable) {
    // Catches ImGui ID collisions and per-frame state that is not reset: both show up as
    // assertions or runaway vertex counts rather than wrong pixels.
    SessionState state;
    MainWindow mw;

    frames(mw, state, 2);
    const int settled = ImGui::GetDrawData()->TotalVtxCount;

    frames(mw, state, 20);
    const int later = ImGui::GetDrawData()->TotalVtxCount;

    EXPECT_EQ(settled, later) << "vertex count drifted across frames — per-frame state leak";
}

// ── Toasts: state observable across frames ──────────────────────────────────

TEST_F(HeadlessUi, ToastIsPendingUntilItsDurationElapses) {
    SessionState state;
    MainWindow mw;
    frame(mw, state);  // establish ImGui's clock before show()

    mw.toasts().show("saved", /*duration_sec=*/0.10);
    EXPECT_TRUE(mw.toasts().has_pending());

    // ImGui::GetTime() advances by DeltaTime per frame, so expiry is deterministic.
    frames(mw, state, 3, /*dt=*/0.05f);  // 0.15s > 0.10s

    EXPECT_FALSE(mw.toasts().has_pending()) << "toast outlived its duration";
}

TEST_F(HeadlessUi, ToastsAccumulateAndDrainIndependently) {
    SessionState state;
    MainWindow mw;
    frame(mw, state);

    mw.toasts().show("first", 0.05);
    mw.toasts().show("second", 1.00);
    EXPECT_TRUE(mw.toasts().has_pending());

    frames(mw, state, 2, 0.05f);          // first expires, second does not
    EXPECT_TRUE(mw.toasts().has_pending());

    frames(mw, state, 3, 0.50f);          // now the second goes too
    EXPECT_FALSE(mw.toasts().has_pending());
}

// ── The unsaved-work guard ──────────────────────────────────────────────────

TEST_F(HeadlessUi, RequestCloseDoesNotQuitImmediately) {
    // The guard that stops a close from discarding work: request_close() must raise the
    // confirmation modal, never quit on its own. Asserting the negative is the point.
    SessionState state;
    MainWindow mw;
    frames(mw, state, 2);
    ASSERT_FALSE(mw.should_quit());

    mw.request_close();

    // Positive half: the confirmation is actually raised. A negative-only assertion
    // here would pass even if request_close() did nothing at all.
    EXPECT_TRUE(mw.close_confirmation_pending());

    frames(mw, state, 3);

    // Negative half: and it does not quit on its own.
    EXPECT_FALSE(mw.should_quit()) << "close quit without the user confirming";
    EXPECT_TRUE(mw.close_confirmation_pending()) << "confirmation vanished unanswered";
}

// ── Keyboard navigation drives the selection ────────────────────────────────

TEST_F(HeadlessUi, DownArrowMovesTheSelectionDownOneRow) {
    SessionState state;
    MainWindow mw;
    frames(mw, state, 2);

    const CellAddress before = mw.grid_state().selection.selected_cell;

    press_key(ImGuiKey_DownArrow);
    frames(mw, state, 2);

    const CellAddress after = mw.grid_state().selection.selected_cell;
    EXPECT_EQ(after.col, before.col);
    EXPECT_EQ(after.row, before.row + 1) << "Down arrow did not advance the selected row";
}
