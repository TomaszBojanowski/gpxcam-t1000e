// The button's gestures (button.cpp) against a fake pin (fake.h): the test clock and loop of the card,
// every event button::poll() returns, in order.
#include <unity.h>

#include <vector>

#include "button.h"
#include "fake.h"

using button::Type;

namespace {

struct Seen {
    Type type;
    uint32_t heldMs;
};

std::vector<Seen> events;

// One pass of the card's loop: the pin as it is, 10 ms later.
void step()
{
    fake::advance(fake::LOOP_STEP_MS);
    const button::Event event = button::poll();
    if (event.type != Type::None)
        events.push_back({event.type, event.heldMs});
}

void wait(uint32_t ms)
{
    for (uint32_t done = 0; done < ms; done += fake::LOOP_STEP_MS)
        step();
}

void press(uint32_t ms)
{
    fake::buttonPressed = true;
    wait(ms);
    fake::buttonPressed = false;
}

// The events since the start of the test, as the types in order.
void expectTypes(std::initializer_list<Type> expected)
{
    TEST_ASSERT_EQUAL(expected.size(), events.size());
    size_t i = 0;
    for (const Type type : expected)
        TEST_ASSERT_TRUE_MESSAGE(events[i++].type == type, "event type");
}

// A fresh button, past the gap of the last test's click.
void start()
{
    fake::buttonPressed = false;
    button::begin();
    fake::advance(10000);
    for (int i = 0; i < 20; i++)
        step();
    events.clear();
}

} // namespace

void test_a_short_press_is_one_event()
{
    start();
    press(200);
    wait(1000);
    expectTypes({Type::ShortPress});
    TEST_ASSERT_UINT32_WITHIN(20, 200, events[0].heldMs);
}

void test_a_long_press_is_reported_once()
{
    start();
    press(5000);
    wait(1000);
    expectTypes({Type::LongPress});
    TEST_ASSERT_UINT32_WITHIN(20, button::LONG_PRESS_MS, events[0].heldMs);
}

void test_a_hold_that_began_before_the_start_is_not_a_long_press()
{
    fake::buttonPressed = true;
    button::begin();
    fake::advance(10000);
    events.clear();
    wait(5000);
    expectTypes({});
    fake::buttonPressed = false;
    wait(1000);
}

void test_click_and_hold_is_pairing()
{
    start();
    press(150);
    wait(300);
    press(4000);
    wait(1000);
    expectTypes({Type::ShortPress, Type::ClickHold});
}

void test_two_quick_presses_are_a_short_press_then_a_double_click()
{
    start();
    press(150);
    wait(200);
    press(150);
    wait(1000);
    expectTypes({Type::ShortPress, Type::DoubleClick});
    TEST_ASSERT_UINT32_WITHIN(20, 150, events[1].heldMs);
}

void test_the_second_press_must_begin_soon_enough()
{
    start();
    press(150);
    wait(button::CLICK_HOLD_GAP_MS + 100);
    press(150);
    wait(1000);
    expectTypes({Type::ShortPress, Type::ShortPress});
}

void test_the_second_press_must_be_short()
{
    start();
    press(150);
    wait(200);
    press(button::DOUBLE_CLICK_MAX_MS + 200);
    wait(1000);
    expectTypes({Type::ShortPress, Type::ShortPress});
}

void test_a_third_press_starts_over()
{
    start();
    press(150);
    wait(200);
    press(150); // the double click
    wait(200);
    press(150); // one press of its own
    wait(1000);
    expectTypes({Type::ShortPress, Type::DoubleClick, Type::ShortPress});
}

// Pairing works after any number of clicks, as without the double click.
void test_click_click_and_hold_is_pairing()
{
    start();
    press(150);
    wait(200);
    press(150); // the double click
    wait(200);
    press(4000);
    wait(1000);
    expectTypes({Type::ShortPress, Type::DoubleClick, Type::ClickHold});
}

// Four quick presses: two double clicks, the third one no part of the first.
void test_four_quick_presses_are_two_double_clicks()
{
    start();
    for (int i = 0; i < 4; i++) {
        press(150);
        wait(200);
    }
    wait(1000);
    expectTypes({Type::ShortPress, Type::DoubleClick, Type::ShortPress, Type::DoubleClick});
}

void test_bounces_do_not_count()
{
    start();
    fake::buttonPressed = true;
    step();
    fake::buttonPressed = false; // shorter than the debounce time
    wait(300);
    expectTypes({});
}

void runButtonTests()
{
    RUN_TEST(test_a_short_press_is_one_event);
    RUN_TEST(test_a_long_press_is_reported_once);
    RUN_TEST(test_a_hold_that_began_before_the_start_is_not_a_long_press);
    RUN_TEST(test_click_and_hold_is_pairing);
    RUN_TEST(test_two_quick_presses_are_a_short_press_then_a_double_click);
    RUN_TEST(test_the_second_press_must_begin_soon_enough);
    RUN_TEST(test_the_second_press_must_be_short);
    RUN_TEST(test_a_third_press_starts_over);
    RUN_TEST(test_click_click_and_hold_is_pairing);
    RUN_TEST(test_four_quick_presses_are_two_double_clicks);
    RUN_TEST(test_bounces_do_not_count);
}
