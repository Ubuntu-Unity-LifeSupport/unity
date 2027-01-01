/*
 * Copyright 2013 Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3, as
 * published by the  Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranties of
 * MERCHANTABILITY, SATISFACTORY QUALITY or FITNESS FOR A PARTICULAR
 * PURPOSE.  See the applicable version of the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of both the GNU Lesser General Public
 * License version 3 along with this program.  If not, see
 * <http://www.gnu.org/licenses/>
 *
 * Authored by: Nick Dedekind <nick.dedekind@canonical.com>
 *
 */

#include <list>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <Nux/Nux.h>
#include <NuxCore/ObjectPtr.h>

#include "dash/DashView.h"
#include "dash/ScopeBar.h"
#include "dash/ApplicationStarter.h"
#include "unity-shared/DashStyle.h"
#include "unity-shared/PanelStyle.h"
#include "unity-shared/UScreen.h"

#include "test_mock_scope.h"
#include "test_utils.h"

#include <X11/keysym.h>

using namespace unity;
using namespace unity::dash;
using namespace testing;

namespace unity
{
namespace dash
{

namespace
{
const char* scopes_default[] =  { "testscope1.scope",
                                  "testscope2.scope",
                                  "testscope3.scope",
                                  "testscope4.scope",
                                  "commands.scope",
                                  NULL };

}

struct HeldSearches
{
  static std::vector<std::pair<std::string, ScopeProxyInterface::SearchCallback>>& Get()
  {
    static std::vector<std::pair<std::string, ScopeProxyInterface::SearchCallback>> searches;
    return searches;
  }

  static Results::Ptr& Rows()
  {
    static Results::Ptr rows = std::make_shared<Results>(ModelType::LOCAL);
    return rows;
  }
};

class HoldingScopeProxy : public MockScopeProxy
{
public:
  HoldingScopeProxy() : MockScopeProxy("", "", 0)
  {
    results.SetGetterFunction([] { return HeldSearches::Rows(); });
  }

  void Search(std::string const& search_hint, glib::HintsMap const&, SearchCallback const& callback, GCancellable*) override
  {
    HeldSearches::Get().push_back({search_hint, callback});
  }
};

class HoldingScope : public Scope
{
public:
  HoldingScope(ScopeData::Ptr const& scope_data)
    : Scope(scope_data)
  {
    Init();
  }

  ScopeProxyInterface::Ptr CreateProxyInterface() const override
  {
    return ScopeProxyInterface::Ptr(new HoldingScopeProxy());
  }
};

class HoldingGSettingsScopes : public MockGSettingsScopes
{
public:
  HoldingGSettingsScopes(const char* scopes_settings[])
    : MockGSettingsScopes(scopes_settings)
  {}

protected:
  Scope::Ptr CreateScope(ScopeData::Ptr const& scope_data) override
  {
    return Scope::Ptr(new HoldingScope(scope_data));
  }
};

class CountingScopeView : public ScopeView
{
public:
  CountingScopeView(Scope::Ptr const& scope)
    : ScopeView(scope, nullptr)
    , has_results(false)
    , first_row_final(true)
    , first_row_matches(true)
    , calls(0)
    , activations(0)
  {}

  bool ActivateFirst() override
  {
    ++calls;
    if (has_results)
      ++activations;
    return has_results;
  }

  bool IsFirstRowFinal() const override
  {
    return first_row_final;
  }

  bool FirstRowMatches(std::string const&) const override
  {
    return first_row_matches;
  }

  bool has_results;
  bool first_row_final;
  bool first_row_matches;
  int calls;
  int activations;
};

struct MockApplicationStarter : public unity::ApplicationStarter {
  typedef std::shared_ptr<MockApplicationStarter> Ptr;
  MOCK_METHOD2(Launch, bool(std::string const&, Time));
};

class TestDashView : public ::testing::Test
{
public:
  TestDashView()
  : application_starter_(std::make_shared<MockApplicationStarter>())
  {}
  virtual ~TestDashView() {}

  class MockDashView  : public DashView
  {
  public:
    MockDashView(Scopes::Ptr const& scopes, ApplicationStarter::Ptr const& application_starter)
    : DashView(scopes, application_starter)
    {
    }

    using DashView::scope_views_;
    using DashView::scope_bar_;
    using DashView::search_bar_;
    using DashView::active_scope_view_;
    using DashView::pending_activation_timeout_;
    using DashView::OnEntryActivated;
    using DashView::FindKeyFocusArea;
    using DashView::FindAreaUnderMouse;
    using DashView::OnScopeRowsArrived;
  };

  struct PendingSetup
  {
    nux::ObjectPtr<MockDashView> view;
    nux::ObjectPtr<CountingScopeView> scope_view;
  };

  // The active scope gets a view that counts activations; its searches are held until FinishSearch.
  PendingSetup SetupSearch(std::string const& text)
  {
    HeldSearches::Get().clear();
    HeldSearches::Rows() = std::make_shared<Results>(ModelType::LOCAL);
    Scopes::Ptr scopes(new HoldingGSettingsScopes(scopes_default));
    PendingSetup setup;
    setup.view = new MockDashView(scopes, application_starter_);
    setup.view->scope_bar_->Activate("testscope1.scope");
    setup.scope_view = new CountingScopeView(scopes->GetScope("testscope1.scope"));
    setup.view->scope_views_["testscope1.scope"] = setup.scope_view;
    setup.view->active_scope_view_ = setup.scope_view;
    setup.scope_view->rows_arrived.connect(sigc::mem_fun(setup.view.GetPointer(), &MockDashView::OnScopeRowsArrived));
    TypeAndWait(setup, text);
    return setup;
  }

  static void TypeAndWait(PendingSetup& setup, std::string const& text)
  {
    setup.view->search_bar_->search_string = text;
    Utils::WaitUntilMSec([text] {
      for (auto const& search : HeldSearches::Get())
        if (search.first == text)
          return true;
      return false;
    }, true, 2000, "search not started");
  }

  // One batch of the running search's results.
  static void DeliverRows(PendingSetup& setup, bool has_results = true)
  {
    setup.scope_view->has_results = has_results;
    HeldSearches::Rows()->end_transaction.emit(0, 1);
  }

  // Completes the held search for text, reporting it as finished for reported (default: text).
  static void FinishSearch(std::string const& text, bool with_error = false, std::string reported = "")
  {
    for (auto const& search : HeldSearches::Get())
    {
      if (search.first == text)
      {
        glib::Error error;
        if (with_error)
        {
          GError** real_err = &error;
          *real_err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED, "failed");
        }
        search.second(reported.empty() ? text : reported, glib::HintsMap(), error);
        return;
      }
    }
    FAIL() << "no search for " << text;
  }

  // Past the 300 ms window started with the search.
  static void WaitPastActivateWindow()
  {
    Utils::WaitForTimeoutMSec(400);
  }

protected:
  dash::Style dash_style_;
  panel::Style panel_style_;
  MockApplicationStarter::Ptr application_starter_;
};

TEST_F(TestDashView, TestConstruct)
{
  Scopes::Ptr scopes(new MockGSettingsScopes(scopes_default));
  nux::ObjectPtr<MockDashView> view(new MockDashView(scopes, application_starter_));

  EXPECT_EQ(view->scope_views_.size(), 5u) << "Error: Incorrect number of scope views (" << view->scope_views_.size() << " != 5)";
}


TEST_F(TestDashView, LensActivatedSignal)
{
  Scopes::Ptr scopes(new MockGSettingsScopes(scopes_default));
  nux::ObjectPtr<MockDashView> view(new MockDashView(scopes, application_starter_));

  LocalResult result;
  result.uri = "application://uri";

  EXPECT_CALL(*application_starter_, Launch("uri", _)).Times(1);
  scopes->GetScopeAtIndex(0)->activated.emit(result, NOT_HANDLED, glib::HintsMap());

  EXPECT_CALL(*application_starter_, Launch("uri", _)).Times(1);
  scopes->GetScopeAtIndex(0)->activated.emit(result, NOT_HANDLED, glib::HintsMap());
}

TEST_F(TestDashView, TestScopeBarIsInvisibleWithCommandScope)
{
  ScopeBar scope_bar;
  Scopes::Ptr scopes(new MockGSettingsScopes(scopes_default));
  nux::ObjectPtr<MockDashView> view(new MockDashView(scopes, application_starter_));

  ASSERT_TRUE(view->scope_bar_->IsVisible());

  view->scope_bar_->Activate("commands.scope");

  EXPECT_FALSE(view->scope_bar_->IsVisible());
}

TEST_F(TestDashView, ReturnAfterWindowWithoutResultsActivatesWhenSearchFinishes)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->activations, 0);

  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnInsideWindowWithoutResultsActivatesWhenSearchFinishes)
{
  auto setup = SetupSearch("xterm");

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);

  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnWithResultsActivatesAtOnce)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  DeliverRows(setup);

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->activations, 1);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnInsideWindowWithResultsActivatesWhenWindowEnds)
{
  auto setup = SetupSearch("xterm");
  DeliverRows(setup);

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->activations, 0);

  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->activations, 1);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, PendingReturnDroppedOnTextChange)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->search_bar_->search_string = "xterm2";
  setup.view->search_bar_->search_string = "xterm";
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnDroppedAfterDeadline)
{
  auto setup = SetupSearch("xterm");
  setup.view->pending_activation_timeout_ = 200;
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  Utils::WaitForTimeoutMSec(300);
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnDroppedOnKeyDown)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->FindKeyFocusArea(nux::NUX_KEYDOWN, XK_Down, 0);
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnKeptOnKeyReleaseModifierAndEnter)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->FindKeyFocusArea(nux::NUX_KEYUP, XK_Return, 0);
  setup.view->FindKeyFocusArea(nux::NUX_KEYDOWN, XK_Return, 0);
  setup.view->FindKeyFocusArea(nux::NUX_KEYDOWN, XK_Shift_L, 0);
  setup.view->FindKeyFocusArea(nux::NUX_KEYUP, XK_Down, 0);
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, PendingReturnDroppedOnMousePressNotMotion)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->FindAreaUnderMouse(nux::Point(10, 10), nux::NUX_MOUSE_MOVE);
  setup.view->OnEntryActivated();
  setup.view->FindAreaUnderMouse(nux::Point(10, 10), nux::NUX_MOUSE_PRESSED);
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnKeptOnMouseMotion)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->FindAreaUnderMouse(nux::Point(10, 10), nux::NUX_MOUSE_MOVE);
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, PendingReturnDroppedOnHide)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.view->AboutToHide();
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnDroppedOnResume)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  UScreen::GetDefault()->resuming.emit();
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnNotActivatedByOtherSearch)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.scope_view->has_results = true;
  FinishSearch("xterm", false, "x");
  EXPECT_EQ(setup.scope_view->activations, 0);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, PendingReturnDroppedOnSearchError)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();

  setup.scope_view->has_results = true;
  FinishSearch("xterm", true);
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, PendingReturnNotReArmedAfterEmptyFinish)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();
  int calls = setup.scope_view->calls;

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->calls, calls + 1);

  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, ReturnAfterSearchFinishedWithoutResultsIsNotKept)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  FinishSearch("xterm");

  setup.view->OnEntryActivated();
  setup.scope_view->has_results = true;
  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 0);
}


// The rows on screen are those of an earlier search in the following tests, until a batch or the finish comes.

TEST_F(TestDashView, OldRowsAreNotActivated)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, FirstBatchActivatesBeforeTheFinish)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup);
  EXPECT_EQ(setup.scope_view->activations, 0);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, EmptyBatchKeepsTheReturn)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup, false);
  Utils::WaitForTimeoutMSec(50);
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, EmptyBatchAndFinishDropTheReturn)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup, false);
  Utils::WaitForTimeoutMSec(50);
  FinishSearch("xterm");
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 0);
}

TEST_F(TestDashView, FilesFirstWaitForTheApplications)
{
  auto setup = SetupSearch("xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  setup.scope_view->first_row_final = false;
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->calls, 0);

  setup.scope_view->first_row_final = true;
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, BatchOfAnOlderUnfinishedSearchDoesNotCount)
{
  auto setup = SetupSearch("pluma");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, OlderUnfinishedSearchIsRememberedOverFurtherLetters)
{
  auto setup = SetupSearch("pluma");
  TypeAndWait(setup, "x");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->calls, 0);
}

TEST_F(TestDashView, UnfinishedSearchOfAShorterTextDoesNotDelay)
{
  auto setup = SetupSearch("xt");
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();

  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, BackToAnEarlierTextItsRowsAreGone)
{
  auto setup = SetupSearch("xterm");
  DeliverRows(setup);
  FinishSearch("xterm");

  // the rows of one of these two are on screen
  TypeAndWait(setup, "pluma");
  TypeAndWait(setup, "mines");
  DeliverRows(setup);

  HeldSearches::Get().clear();
  TypeAndWait(setup, "xterm");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, RowsOfABeginningActivateWhenTheWindowEnds)
{
  auto setup = SetupSearch("xter");
  DeliverRows(setup);
  TypeAndWait(setup, "xterm");

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->calls, 0);
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, RowsOfABeginningWithoutTheTextWait)
{
  auto setup = SetupSearch("xter");
  DeliverRows(setup);
  FinishSearch("xter");
  setup.scope_view->first_row_matches = false;
  TypeAndWait(setup, "xterm");

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, UnsureRowsOfABeginningDoNotCount)
{
  auto setup = SetupSearch("pluma");
  TypeAndWait(setup, "x");
  DeliverRows(setup);
  TypeAndWait(setup, "xterm");

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);
}

TEST_F(TestDashView, RowsOfTheEmptySearchDoNotCount)
{
  auto setup = SetupSearch("pluma");
  FinishSearch("pluma");
  TypeAndWait(setup, "");
  DeliverRows(setup);
  FinishSearch("");
  TypeAndWait(setup, "xterm");

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);
}

TEST_F(TestDashView, LateBatchOfALongerTextMakesTheRowsUnsure)
{
  auto setup = SetupSearch("x");
  DeliverRows(setup);
  FinishSearch("x");
  TypeAndWait(setup, "xk");
  HeldSearches::Get().clear();
  TypeAndWait(setup, "x");
  DeliverRows(setup);

  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("x");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST(TestIsInNameOrProgram, TextIsSoughtInNameAndProgram)
{
  const std::string mines = "application://org.gnome.Mines.desktop";

  EXPECT_TRUE(IsInNameOrProgram("mines", "Мины", mines));
  EXPECT_TRUE(IsInNameOrProgram("мин", "Мины", mines));
  EXPECT_TRUE(IsInNameOrProgram("XTerm", "UXTerm", "application://debian-uxterm.desktop"));
  EXPECT_TRUE(IsInNameOrProgram("gimp", "Editor", "application://gimp-3.0.desktop"));
  EXPECT_FALSE(IsInNameOrProgram("minesx", "Мины", mines));
  EXPECT_TRUE(IsInNameOrProgram("desktop", "Desktop Sharing", "application://vino.desktop"));
}

TEST(TestIsInNameOrProgram, WhatEveryProgramHasDoesNotCount)
{
  for (auto const& text : {"top", "desktop", "org", "gnome", "application", "."})
    EXPECT_FALSE(IsInNameOrProgram(text, "Мины", "application://org.gnome.Mines.desktop")) << text;

  EXPECT_FALSE(IsInNameOrProgram("desk", "XTerm", "application://debian-xterm.desktop"));
  EXPECT_FALSE(IsInNameOrProgram("home", "Notes", "file:///home/user/notes.txt"));
}

TEST_F(TestDashView, LateBatchOfAShorterTextIsNotActivated)
{
  auto setup = SetupSearch("p");
  TypeAndWait(setup, "pluma");
  setup.view->OnEntryActivated();

  // "Passwords" first
  setup.scope_view->first_row_matches = false;
  DeliverRows(setup);
  WaitPastActivateWindow();
  setup.view->OnEntryActivated();
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->calls, 0);

  setup.scope_view->first_row_matches = true;
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, FinishSettlesRowsWithoutTheTextInTheirName)
{
  auto setup = SetupSearch("ca");
  TypeAndWait(setup, "calc");
  setup.view->OnEntryActivated();
  setup.scope_view->first_row_matches = false;
  DeliverRows(setup);
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);

  FinishSearch("calc");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnAfterTheFinishDoesNotAskForTheName)
{
  auto setup = SetupSearch("ca");
  TypeAndWait(setup, "calc");
  setup.scope_view->first_row_matches = false;
  DeliverRows(setup);
  WaitPastActivateWindow();
  FinishSearch("calc");

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, NameDoesNotMatterAfterAFinishedShorterSearch)
{
  auto setup = SetupSearch("ca");
  FinishSearch("ca");
  TypeAndWait(setup, "calc");
  setup.view->OnEntryActivated();
  setup.scope_view->first_row_matches = false;
  DeliverRows(setup);
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnAfterAnErrorSearchesAgain)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");
  WaitPastActivateWindow();
  FinishSearch("xterm", true);
  HeldSearches::Get().clear();

  setup.view->OnEntryActivated();
  EXPECT_EQ(setup.scope_view->calls, 0);
  Utils::WaitUntilMSec([] { return !HeldSearches::Get().empty(); }, true, 2000, "no second search");
  ASSERT_EQ(HeldSearches::Get().size(), 1u);

  FinishSearch("xterm");
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, SecondErrorDropsTheReturn)
{
  auto setup = SetupSearch("xterm");
  WaitPastActivateWindow();
  FinishSearch("xterm", true);
  HeldSearches::Get().clear();
  setup.view->OnEntryActivated();
  Utils::WaitUntilMSec([] { return !HeldSearches::Get().empty(); }, true, 2000, "no second search");

  setup.scope_view->has_results = true;
  FinishSearch("xterm", true);
  WaitPastActivateWindow();
  EXPECT_EQ(HeldSearches::Get().size(), 1u);
  EXPECT_EQ(setup.scope_view->calls, 0);
}

TEST_F(TestDashView, SameTextAgainKeepsItsRows)
{
  auto setup = SetupSearch("xterm");
  DeliverRows(setup);
  FinishSearch("xterm");
  WaitPastActivateWindow();
  HeldSearches::Get().clear();

  setup.view->search_bar_->ForceLiveSearch();
  Utils::WaitUntilMSec([] { return !HeldSearches::Get().empty(); }, true, 2000, "no second search");
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, ReturnBeforeTheTextIsSentIsKept)
{
  auto setup = SetupSearch("xter");
  DeliverRows(setup);
  setup.scope_view->first_row_matches = false;
  Utils::WaitForTimeoutMSec(270);

  // the window of "xter" ends while "xterm" still waits to be sent
  setup.view->search_bar_->search_string = "xterm";
  setup.view->OnEntryActivated();
  Utils::WaitForTimeoutMSec(35);
  EXPECT_EQ(setup.scope_view->calls, 0);

  Utils::WaitForTimeoutMSec(400);
  setup.scope_view->first_row_matches = true;
  DeliverRows(setup);
  Utils::WaitForTimeoutMSec(50);
  EXPECT_EQ(setup.scope_view->activations, 1);
}

TEST_F(TestDashView, RowsOfAnotherTextDoNotCountBeforeTheNewOneIsSent)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  Utils::WaitForTimeoutMSec(270);

  setup.view->search_bar_->search_string = "xterm";
  setup.view->OnEntryActivated();
  Utils::WaitForTimeoutMSec(35);
  EXPECT_EQ(setup.scope_view->calls, 0);
}

TEST_F(TestDashView, RowsOfAReplacedModelDoNotCount)
{
  auto setup = SetupSearch("pluma");
  DeliverRows(setup);
  FinishSearch("pluma");
  TypeAndWait(setup, "xterm");

  setup.scope_view->has_results = true;
  HeldSearches::Rows()->SetModel(glib::Object<DeeModel>(dee_sequence_model_new()));
  EXPECT_FALSE(setup.scope_view->HasRowsFor("xterm"));
  setup.view->OnEntryActivated();
  WaitPastActivateWindow();
  EXPECT_EQ(setup.scope_view->calls, 0);
}

}
}
