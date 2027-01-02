// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
 * Copyright (C) 2027 Ubuntu Unity Life Support
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <functional>
#include <gmock/gmock.h>
#include <memory>
#include <vector>

#include <UnityCore/Variant.h>

#include "test_utils.h"
#include "unity-shared/CallWhenReady.h"

using namespace testing;
using namespace unity;

namespace
{
// Never the name of a real program: this must not reach one in a session
const std::string NAME = "com.canonical.Unity.Test.CallWhenReady";
const std::string PATH = "/com/canonical/Unity/Test";
const std::string INTERFACE = "com.canonical.Unity.Test.Operations";
const std::string METHOD = "Operate";

const gchar* INTROSPECTION =
  "<node><interface name='com.canonical.Unity.Test.Operations'><method name='Operate'/></interface></node>";

// A program of its own on the bus
struct Program
{
  Program(std::string const& address)
    : node(g_dbus_node_info_new_for_xml(INTROSPECTION, nullptr))
    , calls(0)
    , fail(false)
  {
    auto flags = static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT|
                                                   G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION);
    bus = g_dbus_connection_new_for_address_sync(address.c_str(), flags, nullptr, nullptr, nullptr);
  }

  ~Program()
  {
    g_dbus_connection_close_sync(bus, nullptr, nullptr);
    g_dbus_node_info_unref(node);
  }

  void BusCall(const gchar* method, GVariant* parameters)
  {
    glib::Variant result(g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                     "org.freedesktop.DBus", method, parameters, nullptr,
                                                     G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr), glib::StealRef());
  }

  void TakeName()
  {
    const guint32 replace_and_allow_it = 3;
    BusCall("RequestName", g_variant_new("(su)", NAME.c_str(), replace_and_allow_it));
  }

  void AddInterface()
  {
    static const GDBusInterfaceVTable vtable = { OnCall, nullptr, nullptr, {} };
    g_dbus_connection_register_object(bus, PATH.c_str(), node->interfaces[0], &vtable, this, nullptr, nullptr);
  }

  // With the interface, but questions about it wait for AnswerQuestions()
  void HoldQuestions()
  {
    static const gchar* properties =
      "<node><interface name='org.freedesktop.DBus.Properties'><method name='GetAll'>"
      "<arg type='s' direction='in'/><arg type='a{sv}' direction='out'/></method></interface></node>";
    static const GDBusSubtreeVTable vtable = { Enumerate, Introspect, Dispatch, {} };
    properties_node.reset(g_dbus_node_info_new_for_xml(properties, nullptr), g_dbus_node_info_unref);
    g_dbus_connection_register_subtree(bus, PATH.c_str(), &vtable,
                                       G_DBUS_SUBTREE_FLAGS_DISPATCH_TO_UNENUMERATED_NODES, this, nullptr, nullptr);
  }

  void AnswerQuestions()
  {
    for (auto* question : questions)
      g_dbus_method_invocation_return_value(question, g_variant_new("(a{sv})", nullptr));
    questions.clear();
  }

  static void OnCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method,
                     GVariant*, GDBusMethodInvocation* invocation, gpointer data)
  {
    auto* self = static_cast<Program*>(data);

    if (std::string(method) == "GetAll")
    {
      self->questions.push_back(invocation);
      if (self->on_question)
        self->on_question();
      return;
    }

    ++self->calls;

    if (self->fail)
      g_dbus_method_invocation_return_dbus_error(invocation, "com.canonical.Unity.Test.Error", "No");
    else
      g_dbus_method_invocation_return_value(invocation, nullptr);
  }

  static gchar** Enumerate(GDBusConnection*, const gchar*, const gchar*, gpointer)
  {
    return g_new0(gchar*, 1);
  }

  static GDBusInterfaceInfo** Introspect(GDBusConnection*, const gchar*, const gchar*, const gchar*, gpointer data)
  {
    auto* self = static_cast<Program*>(data);
    auto** infos = g_new0(GDBusInterfaceInfo*, 3);
    infos[0] = g_dbus_interface_info_ref(self->properties_node->interfaces[0]);
    infos[1] = g_dbus_interface_info_ref(self->node->interfaces[0]);
    return infos;
  }

  static const GDBusInterfaceVTable* Dispatch(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                              const gchar*, gpointer* out_data, gpointer data)
  {
    static const GDBusInterfaceVTable vtable = { OnCall, nullptr, nullptr, {} };
    *out_data = data;
    return &vtable;
  }

  glib::Object<GDBusConnection> bus;
  GDBusNodeInfo* node;
  std::shared_ptr<GDBusNodeInfo> properties_node;
  std::vector<GDBusMethodInvocation*> questions;
  unsigned calls;
  bool fail;
  std::function<void()> on_question;
};

struct TestCallWhenReady : Test
{
  static void SetUpTestCase()
  {
    test_bus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(test_bus);
    address = g_test_dbus_get_bus_address(test_bus);
  }

  static void TearDownTestCase()
  {
    g_test_dbus_stop(test_bus);
    g_object_unref(test_bus);
  }

  static GTestDBus* test_bus;
  static std::string address;
};

GTestDBus* TestCallWhenReady::test_bus = nullptr;
std::string TestCallWhenReady::address;

TEST_F(TestCallWhenReady, InterfaceThere)
{
  Program program(address);
  program.AddInterface();
  program.TakeName();

  CallWhenReady call(NAME, PATH, INTERFACE, 1000);
  unsigned finished = 0;
  call.finished.connect([&] { ++finished; });
  call.Call(METHOD);
  EXPECT_TRUE(call.IsWaiting());
  EXPECT_EQ(finished, 0u);
  Utils::WaitUntilMSec([&] { return program.calls == 1; });
  EXPECT_FALSE(call.IsWaiting());

  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 1u);
  EXPECT_EQ(finished, 1u);
}

TEST_F(TestCallWhenReady, NameAndInterfaceLate)
{
  Program program(address);
  CallWhenReady call(NAME, PATH, INTERFACE, 2000);
  call.Call(METHOD);

  Utils::WaitForTimeoutMSec(250);
  program.TakeName();
  Utils::WaitForTimeoutMSec(300);
  EXPECT_TRUE(call.IsWaiting());
  program.AddInterface();

  Utils::WaitUntilMSec([&] { return program.calls == 1; });
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 1u);
}

TEST_F(TestCallWhenReady, InterfaceAfterTheLimit)
{
  Program program(address);
  program.TakeName();
  CallWhenReady call(NAME, PATH, INTERFACE, 300);
  unsigned finished = 0;
  call.finished.connect([&] { ++finished; });
  call.Call(METHOD);

  Utils::WaitUntilMSec([&] { return !call.IsWaiting(); });
  program.AddInterface();
  Utils::WaitForTimeoutMSec(400);
  EXPECT_EQ(program.calls, 0u);
  EXPECT_EQ(finished, 1u);

  call.Call(METHOD);
  Utils::WaitUntilMSec([&] { return program.calls == 1; });
}

TEST_F(TestCallWhenReady, AnswerAfterTheLimit)
{
  Program program(address);
  program.HoldQuestions();
  program.TakeName();
  CallWhenReady call(NAME, PATH, INTERFACE, 300);
  call.Call(METHOD);

  Utils::WaitUntilMSec([&] { return !call.IsWaiting(); });
  ASSERT_EQ(program.questions.size(), 1u);
  program.AnswerQuestions();
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 0u);

  call.Call(METHOD);
  Utils::WaitUntilMSec([&] { return !program.questions.empty(); });
  program.AnswerQuestions();
  Utils::WaitUntilMSec([&] { return program.calls == 1; });
}

// The limit comes first here. That the clock is asked before the call matters
// after a suspend, which a test can't make.
TEST_F(TestCallWhenReady, NotCalledWhenLoopStoodStill)
{
  Program program(address);
  program.HoldQuestions();
  program.TakeName();
  CallWhenReady call(NAME, PATH, INTERFACE, 300);
  call.Call(METHOD);

  // The main loop stands still, as in a busy shell, until both are there
  Utils::WaitUntilMSec([&] { return !program.questions.empty(); });
  program.AnswerQuestions();
  g_dbus_connection_flush_sync(program.bus, nullptr, nullptr);
  g_usleep(500 * 1000);

  Utils::WaitForTimeoutMSec(300);
  EXPECT_FALSE(call.IsWaiting());
  EXPECT_EQ(program.calls, 0u);
}

TEST_F(TestCallWhenReady, AnotherOwnerIsNotCalledUnasked)
{
  Program first(address), second(address);
  first.HoldQuestions();
  first.TakeName();
  second.HoldQuestions();
  first.on_question = [&] { second.TakeName(); first.AnswerQuestions(); };

  CallWhenReady call(NAME, PATH, INTERFACE, 1000);
  call.Call(METHOD);
  Utils::WaitUntilMSec([&] { return first.calls == 1; });
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(first.calls, 1u);
  EXPECT_EQ(second.calls, 0u);
  EXPECT_TRUE(second.questions.empty());
}

TEST_F(TestCallWhenReady, ErrorIsNotRepeated)
{
  Program program(address);
  program.fail = true;
  program.AddInterface();
  program.TakeName();

  CallWhenReady call(NAME, PATH, INTERFACE, 1000);
  call.Call(METHOD);
  Utils::WaitUntilMSec([&] { return program.calls == 1; });
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 1u);
  EXPECT_FALSE(call.IsWaiting());
}

TEST_F(TestCallWhenReady, SecondCallWhileWaiting)
{
  Program program(address);
  program.TakeName();
  CallWhenReady call(NAME, PATH, INTERFACE, 1000);
  call.Call(METHOD);
  Utils::WaitForTimeoutMSec(50);
  call.Call(METHOD);
  program.AddInterface();

  Utils::WaitUntilMSec([&] { return program.calls > 0; });
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 1u);
}

TEST_F(TestCallWhenReady, DestroyedWhileWaiting)
{
  Program program(address);
  program.HoldQuestions();
  program.TakeName();

  {
    CallWhenReady call(NAME, PATH, INTERFACE, 1000);
    call.Call(METHOD);
    Utils::WaitUntilMSec([&] { return !program.questions.empty(); });
  }

  program.AnswerQuestions();
  Utils::WaitForTimeoutMSec(300);
  EXPECT_EQ(program.calls, 0u);
}

}
