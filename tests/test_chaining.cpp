// Intent chaining: request_chained, "role": "router", deferred present, the
// attested chain in the chooser, cascading cancel, the paused backstop and one
// `completed` from the last screen to who asked first.
//
// The world: Chat's backend asks delivery_module (a router, and Chat's direct
// dependency) to resolve a send block; delivery_module passes it on to
// rln.ensure_membership, which two apps provide.

#include <logos_test.h>

#include "intent_broker.h"
#include "intent_rules.h"
#include "test_support.h"

using namespace intents;
using test::ofKind;
using test::pkg;
using test::workOfKind;

namespace {

using K = Effect::Kind;

json deps(std::initializer_list<const char*> names)
{
    json out = json::array();
    for (const char* n : names) out.push_back(json{{"name", n}, {"version", ">=0.1.0"}});
    return out;
}

json routerProvide(const char* intent)
{
    return json{{"intent", intent},
                {"role", "router"},
                {"params", json::array({json{{"name", "error_code"}, {"type", "string"}, {"required", true}}})},
                {"result", json::array({json{{"name", "resolved"}, {"type", "bool"}, {"required", true}},
                                        json{{"name", "can_retry"}, {"type", "bool"}, {"required", true}}})}};
}

struct Chain {
    IntentRegistry registry;
    IntentBroker broker;
    std::int64_t now = 1000;

    explicit Chain(BrokerConfig config = {}, bool secondRouter = false, bool chatDependsOnDelivery = true)
        : broker(registry, test::counterIds(), config)
    {
        registry.declareShell("basecamp", "basecamp.", {}, {}, {}, "Basecamp", "");
        json chat = pkg("chat_ui_backend", "core", json::array(),
                        json::array({json{{"intent", "delivery.resolve_send_block"}}}));
        if (chatDependsOnDelivery) chat["dependencies"] = deps({"chat_module", "delivery_module"});
        registry.ingest("chat_ui_backend", chat, "Chat", "");
        registry.ingest("delivery_module",
                        pkg("delivery_module", "core", json::array({routerProvide("delivery.resolve_send_block")}),
                            json::array({json{{"intent", "rln.ensure_membership"},
                                              {"need", "a messaging membership to send"}},
                                         json{{"intent", "delivery.resolve_send_block"}}})),
                        "Delivery", "");
        if (secondRouter)
            registry.ingest("other_router",
                            pkg("other_router", "core", json::array({routerProvide("delivery.resolve_send_block")})),
                            "Other", "");
        const json ensure = json::array({json{
            {"intent", "rln.ensure_membership"},
            {"result", json::array({json{{"name", "registered"}, {"type", "bool"}, {"required", true}}})}}});
        registry.ingest("rln_ui_backend", pkg("rln_ui_backend", "core", ensure), "RLN Membership", "");
        registry.ingest("keycard_backend", pkg("keycard_backend", "core", ensure), "Keycard membership", "");
        broker.setClaimed();
    }

    // Chat asks, and the presenter opens it (the click in Chat).
    IntentBroker::Ticket ask(const std::string& requester = "chat_ui_backend")
    {
        const auto t = broker.submit(requester, "delivery.resolve_send_block",
                                     json{{"error_code", "not_propagated"}}, false, now);
        for (const json& item : workOfKind(broker.takeWork(), "pending"))
            broker.answer(item["id"].get<std::string>(), json{{"action", "open"}}, now);
        return t;
    }
    std::vector<Effect> delivers() { return ofKind(broker.takeEffects(), K::Deliver); }
    json result(const IntentBroker::Ticket& t, const std::string& requester)
    {
        return broker.result(requester, t.handle, t.receipt);
    }
    std::string error(const IntentBroker::Ticket& t, const std::string& requester = "chat_ui_backend")
    {
        const json r = result(t, requester);
        if (r.value("state", "") != "settled") return "<" + r.value("state", r.value("error", "?")) + ">";
        return r["result"]["error"].get<std::string>();
    }
    void advance(std::int64_t ms)
    {
        now += ms;
        broker.tick(now);
    }
};

// Delivery took it silently and asked for the next hop.
struct Hop1 {
    IntentBroker::Ticket chat;
    std::string d1;
    IntentBroker::Ticket child;
};
Hop1 throughDelivery(Chain& c)
{
    Hop1 h;
    h.chat = c.ask();
    const auto d = c.delivers();
    LOGOS_ASSERT_EQ(d.size(), std::size_t(1));
    h.d1 = d.at(0).dispatchId;
    c.broker.deliveryOutcome(h.d1, true, true, c.now, false);
    const auto t = c.broker.submitChained("delivery_module", h.d1, "rln.ensure_membership",
                                          json{{"network", "logos.test"}}, c.now);
    LOGOS_ASSERT_TRUE(t.error.empty());
    h.child = t.ticket;
    return h;
}

} // namespace

// The whole flow: no chooser for the router, one chooser for the app with the
// chain and the need, the screen raised once taken, the person returned once.
LOGOS_TEST(a_chain_through_a_direct_dependency_router_shows_one_chooser_and_returns_once)
{
    Chain c;
    const auto t = c.ask();
    // Straight to delivery_module: it is Chat's direct dependency and the one router.
    LOGOS_ASSERT_TRUE(workOfKind(c.broker.takeWork(), "choose").empty());
    const auto d = c.delivers();
    LOGOS_ASSERT_EQ(d.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(d[0].module, std::string("delivery_module"));
    const std::string d1 = d[0].dispatchId;
    c.broker.deliveryOutcome(d1, true, true, c.now, false);
    LOGOS_ASSERT_TRUE(workOfKind(c.broker.takeWork(), "present").empty());

    const auto child = c.broker.submitChained("delivery_module", d1, "rln.ensure_membership",
                                              json{{"network", "logos.test"}}, c.now);
    LOGOS_ASSERT_TRUE(child.error.empty());
    const auto shown = workOfKind(c.broker.takeWork(), "choose");
    LOGOS_ASSERT_EQ(shown.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(shown[0]["originRequester"].get<std::string>(), std::string("chat_ui_backend"));
    LOGOS_ASSERT_EQ(shown[0]["need"].get<std::string>(), std::string("a messaging membership to send"));
    LOGOS_ASSERT_EQ(shown[0]["chain"].size(), std::size_t(2));
    LOGOS_ASSERT_EQ(shown[0]["chain"][0]["displayName"].get<std::string>(), std::string("Chat"));
    LOGOS_ASSERT_EQ(shown[0]["chain"][1]["module"].get<std::string>(), std::string("delivery_module"));
    LOGOS_ASSERT_EQ(shown[0]["providers"].size(), std::size_t(2));

    c.broker.answer(shown[0]["id"].get<std::string>(), json{{"action", "choose"}, {"provider", "rln_ui_backend"}},
                    c.now);
    const auto d2 = c.delivers();
    LOGOS_ASSERT_EQ(d2.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(d2[0].requester, std::string("delivery_module"));
    c.broker.deliveryOutcome(d2[0].dispatchId, true, true, c.now);
    const auto present = workOfKind(c.broker.takeWork(), "present");
    LOGOS_ASSERT_EQ(present.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(present[0]["provider"].get<std::string>(), std::string("rln_ui_backend"));

    // The membership app answers: delivery hears it, nobody is moved yet.
    LOGOS_ASSERT_TRUE(c.broker.respond("rln_ui_backend", d2[0].dispatchId, true, json{{"registered", true}}, "", c.now));
    LOGOS_ASSERT_TRUE(workOfKind(c.broker.takeWork(), "completed").empty());
    LOGOS_ASSERT_TRUE(c.result(child.ticket, "delivery_module")["result"]["data"]["registered"].get<bool>());

    // Delivery translates, Chat gets delivery's answer, the person goes back once.
    LOGOS_ASSERT_TRUE(c.broker.respond("delivery_module", d1, true, json{{"resolved", true}, {"can_retry", true}}, "", c.now));
    const json r = c.result(t, "chat_ui_backend");
    LOGOS_ASSERT_TRUE(r["result"]["data"]["can_retry"].get<bool>());
    LOGOS_ASSERT_FALSE(r["result"]["data"].contains("registered"));
    const auto completed = workOfKind(c.broker.takeWork(), "completed");
    LOGOS_ASSERT_EQ(completed.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(completed[0]["dispatch"].get<std::string>(), d2[0].dispatchId);
    LOGOS_ASSERT_EQ(completed[0]["requester"].get<std::string>(), std::string("chat_ui_backend"));
    LOGOS_ASSERT_EQ(completed[0]["provider"].get<std::string>(), std::string("rln_ui_backend"));
    LOGOS_ASSERT_EQ(completed[0]["by"].get<std::string>(), std::string("provider"));
}

// Invariant 1: a router never presents a screen.
LOGOS_TEST(a_router_that_asks_to_present_is_refused)
{
    Chain c;
    const auto t = c.ask();
    const std::string d1 = c.delivers().at(0).dispatchId;
    c.broker.deliveryOutcome(d1, true, true, c.now);   // no "present": false
    LOGOS_ASSERT_TRUE(workOfKind(c.broker.takeWork(), "present").empty());
    LOGOS_ASSERT_EQ(c.error(t), err::failed);
}

// Invariant 2: a router can't say yes on its own.
LOGOS_TEST(a_router_ok_without_a_consented_hop_is_refused)
{
    Chain c;
    const auto t = c.ask();
    const std::string d1 = c.delivers().at(0).dispatchId;
    c.broker.deliveryOutcome(d1, true, true, c.now, false);
    LOGOS_ASSERT_FALSE(c.broker.respond("delivery_module", d1, true, json{{"resolved", true}, {"can_retry", true}}, "", c.now));
    LOGOS_ASSERT_EQ(c.error(t), err::failed);
}

// ... nor on a hop the person turned down.
LOGOS_TEST(a_router_ok_after_its_hop_was_cancelled_is_refused)
{
    Chain c;
    const Hop1 h = throughDelivery(c);
    const auto shown = workOfKind(c.broker.takeWork(), "choose");
    c.broker.answer(shown.at(0)["id"].get<std::string>(), json{{"action", "cancel"}}, c.now);
    LOGOS_ASSERT_EQ(c.error(h.child, "delivery_module"), err::cancelled);
    LOGOS_ASSERT_FALSE(c.broker.respond("delivery_module", h.d1, true, json{{"resolved", true}, {"can_retry", true}}, "", c.now));
    LOGOS_ASSERT_EQ(c.error(h.chat), err::failed);
}

// Invariant 3: no chooser skip unless the router is the requester's direct dependency ...
LOGOS_TEST(a_router_that_is_not_a_direct_dependency_is_chosen_by_the_person)
{
    Chain c({}, false, /*chatDependsOnDelivery=*/false);
    c.ask();
    LOGOS_ASSERT_TRUE(c.delivers().empty());
    LOGOS_ASSERT_EQ(workOfKind(c.broker.takeWork(), "choose").size(), std::size_t(1));
}

// ... and the one router for the intent.
LOGOS_TEST(two_routers_for_one_intent_are_chosen_by_the_person)
{
    Chain c({}, /*secondRouter=*/true);
    c.ask();
    LOGOS_ASSERT_TRUE(c.delivers().empty());
    LOGOS_ASSERT_EQ(workOfKind(c.broker.takeWork(), "choose").size(), std::size_t(1));
}

LOGOS_TEST(only_the_holder_of_a_dispatch_can_chain_and_only_what_it_declares)
{
    Chain c;
    c.ask();
    const std::string d1 = c.delivers().at(0).dispatchId;
    LOGOS_ASSERT_EQ(c.broker.submitChained("rln_ui_backend", d1, "rln.ensure_membership", json::object(), c.now).error,
                    std::string("unknown_dispatch"));
    LOGOS_ASSERT_EQ(c.broker.submitChained("delivery_module", "nope", "rln.ensure_membership", json::object(), c.now).error,
                    std::string("unknown_dispatch"));
    LOGOS_ASSERT_EQ(c.broker.submitChained("delivery_module", d1, "share.text", json::object(), c.now).error,
                    err::notDeclared);
}

// One click, at most one linear chain: one child per dispatch, no loops, a depth cap.
LOGOS_TEST(a_second_child_a_loop_and_a_deep_chain_are_refused)
{
    {
        Chain c;
        const Hop1 h = throughDelivery(c);
        LOGOS_ASSERT_EQ(c.broker.submitChained("delivery_module", h.d1, "rln.ensure_membership", json::object(), c.now).error,
                        err::failed);
    }
    {
        Chain c;
        c.ask();
        const std::string d1 = c.delivers().at(0).dispatchId;
        // Back to the intent it is answering.
        LOGOS_ASSERT_EQ(c.broker.submitChained("delivery_module", d1, "delivery.resolve_send_block",
                                               json{{"error_code", "x"}}, c.now).error,
                        err::failed);
    }
    {
        BrokerConfig cfg;
        cfg.maxChainDepth = 1;
        Chain c(cfg);
        c.ask();
        const std::string d1 = c.delivers().at(0).dispatchId;
        LOGOS_ASSERT_EQ(c.broker.submitChained("delivery_module", d1, "rln.ensure_membership", json::object(), c.now).error,
                        err::failed);
    }
}

// Cancelling the first hop takes the chooser of the next one down.
LOGOS_TEST(cancelling_the_first_hop_cancels_the_next)
{
    Chain c;
    const Hop1 h = throughDelivery(c);
    const auto shown = workOfKind(c.broker.takeWork(), "choose");
    LOGOS_ASSERT_EQ(shown.size(), std::size_t(1));
    LOGOS_ASSERT_TRUE(c.broker.cancel("chat_ui_backend", h.chat.handle, h.chat.receipt, c.now));
    LOGOS_ASSERT_EQ(c.error(h.chat), err::cancelled);
    LOGOS_ASSERT_EQ(c.error(h.child, "delivery_module"), err::cancelled);
    const auto dismissed = workOfKind(c.broker.takeWork(), "dismiss");
    LOGOS_ASSERT_EQ(dismissed.size(), std::size_t(1));
    LOGOS_ASSERT_EQ(dismissed[0]["work"].get<std::string>(), shown[0]["id"].get<std::string>());
}

// The first hop waits as long as the person takes on the next, then has its
// own short deadline to answer.
LOGOS_TEST(the_first_hop_waits_for_the_next_then_answers_in_time)
{
    BrokerConfig cfg;
    Chain c(cfg);
    const Hop1 h = throughDelivery(c);
    c.advance(cfg.backstopMs - 1000);   // the person reads the chooser a long time
    LOGOS_ASSERT_EQ(c.error(h.chat), std::string("<pending>"));
    const auto shown = workOfKind(c.broker.takeWork(), "choose");
    c.broker.answer(shown.at(0)["id"].get<std::string>(), json{{"action", "choose"}, {"provider", "keycard_backend"}},
                    c.now);
    const auto d2 = c.delivers().at(0);
    c.broker.deliveryOutcome(d2.dispatchId, true, true, c.now);
    c.advance(cfg.backstopMs - 1000);   // and longer in the app
    LOGOS_ASSERT_EQ(c.error(h.chat), std::string("<pending>"));
    LOGOS_ASSERT_TRUE(c.broker.respond("keycard_backend", d2.dispatchId, true, json{{"registered", true}}, "", c.now));
    c.advance(cfg.responseMs + 1);      // delivery never translates it
    LOGOS_ASSERT_EQ(c.error(h.chat), err::timeout);
}
