#include "spark_wiring_constants.h"
#include "application.h"
#include "unit-test/unit-test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <vector>
#include <stdlib.h>

bool rand_value_set = false;

void random_seed_from_cloud(unsigned int value)
{
	rand_value_set = true;
}

test(RANDOM_01_value_set_from_cloud)
{
	assertTrue(rand_value_set);
}

template <std::size_t size> void fillBuf(std::array<int, size>& buf, int min, int max) {
    int count = size;
    while (count-->0) {
        buf[count] = random(min, max);
    }
}

test(RANDOM_02_values_consistent_with_the_same_seed) {
    std::array<int, 100> buf1;
    std::array<int, 100> buf2;
    randomSeed(42);
    fillBuf(buf1, 20, 30);

    randomSeed(42);
    fillBuf(buf2, 20, 30);

    assertTrue(buf1==buf2);
}


test(RANDOM_03_values_different_with_different_seeds) {
    std::array<int, 100> buf1;
    std::array<int, 100> buf2;
    randomSeed(42);
    fillBuf(buf1, 20, 30);

    randomSeed(43);
    fillBuf(buf2, 20, 30);
    assertFalse(buf1==buf2);
}

test(RANDOM_04_zero_returns_zero) {
    assertEqual(random(0), 0);
}

test(RANDOM_05_empty_range_returns_min) {
    assertEqual(random(10, 5),10);
    assertEqual(random(20, 20),20);
}

test(RANDOM_06_closed_range_returns_same_value) {
    assertEqual(random(10,10),10);
    assertEqual(random(11,11),11);
    assertEqual(random(-3,-3),-3);
}

void assertRandomRange(int min, int max, int iterations) {
    while (iterations-->0) {
        int r = random(min, max);
        assertMoreOrEqual(r,  min);
        assertLess(r, max);
    }
}

test(RANDOM_07_positive_range_values_are_within_range) {
    assertRandomRange(20,30, 1000);
}

test(RANDOM_08_negative_range_values_are_within_range) {
    assertRandomRange(-30,-20, 1000);
}

test(RANDOM_09_zero_crossing_range_values_are_within_range) {
    assertRandomRange(-10,10, 1000);
}

namespace {

const size_t SEED_ONE_SEQUENCE_SIZE = 1000;

std::vector<int> seedOneSequence() {
    std::vector<int> seq;
    Thread th("seed_one", [&seq]() {
        srand(1);
        for (size_t i = 0; i < SEED_ONE_SEQUENCE_SIZE; ++i) {
            seq.push_back(rand());
        }
    });
    th.join();
    return seq;
}

bool isInSequence(const std::vector<int>& seq, int value) {
    return std::find(seq.begin(), seq.end(), value) != seq.end();
}

int firstRandInNewThread() {
    int value = 0;
    Thread th("first_rand", [&value]() {
        value = rand();
    });
    th.join();
    return value;
}

} // anonymous

test(RANDOM_10_new_threads_are_seeded) {
    const auto seq = seedOneSequence();
    const int a = firstRandInNewThread();
    const int b = firstRandInNewThread();
    assertFalse(isInSequence(seq, a));
    assertFalse(isInSequence(seq, b));
    assertNotEqual(a, b);
}

test(RANDOM_11_timer_thread_is_seeded) {
    const auto seq = seedOneSequence();
    std::atomic<bool> done(false);
    int value = 0;
    Timer t(1, [&done, &value]() {
        value = rand();
        done = true;
    }, true);
    assertTrue(t.start());
    for (const auto start = millis(); !done && millis() - start < 1000;) {
        delay(1);
    }
    assertTrue(done);
    assertFalse(isInSequence(seq, value));
}
