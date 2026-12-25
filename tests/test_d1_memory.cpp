// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <sys/mman.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include "core/d1_memory.h"

using namespace Core::D1Memory;

TEST(D1Memory, AsksWithoutFaulting) {
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    auto* pages = static_cast<u8*>(
        mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    ASSERT_NE(pages, MAP_FAILED);
    ASSERT_EQ(mprotect(pages + page, page, PROT_NONE), 0);
    const u64 good = reinterpret_cast<u64>(pages);
    const u64 bad = good + page;
    u32 value = 0x12345678;
    u32 out = 0;

    EXPECT_TRUE(Paste(good, &value, sizeof(value)));
    EXPECT_TRUE(Copy(good, &out, sizeof(out)));
    EXPECT_EQ(out, value);
    EXPECT_FALSE(Faults(good, page));
    EXPECT_FALSE(Copy(bad, &out, sizeof(out)));
    EXPECT_FALSE(Paste(bad, &value, sizeof(value)));
    EXPECT_TRUE(Faults(bad, 1));
    EXPECT_FALSE(Copy(bad - 2, &out, sizeof(out))); // half of it unreadable
    EXPECT_TRUE(Faults(bad - 2, sizeof(out)));
    EXPECT_TRUE(Faults(0x10, 8));

    munmap(pages, 2 * page);
}
