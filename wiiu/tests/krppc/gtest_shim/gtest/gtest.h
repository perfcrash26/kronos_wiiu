/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos; see yabause/COPYING) */
/* krppcu U2: the part of googletest the upstream SH-2 tests (yabause/src/port/linux/test/*.cpp) use, so they build
 * unchanged into the krppcu runner without googletest: ::testing::Test, TEST_F, EXPECT_EQ. Tests register at static
 * initialisation; case_u2.cpp runs them (krppcu_gtest_run) once per core. */
#ifndef KRPPCU_GTEST_SHIM_H
#define KRPPCU_GTEST_SHIM_H

namespace testing {
class Test {
public:
	virtual ~Test() {}
	virtual void SetUp() {}
	virtual void TearDown() {}
	virtual void TestBody() = 0;
};
}

typedef ::testing::Test *(*krppcu_gtest_make)();
/* a registered test: fixture and name, its factory */
struct krppcu_gtest_reg {
	krppcu_gtest_reg(const char *fixture, const char *name, krppcu_gtest_make make);
};
/* one EXPECT_EQ failed in the running test (the first one of a test is kept as its description) */
void krppcu_gtest_failed(const char *file, int line, const char *expr, unsigned long long want,
			 unsigned long long got);

template <class A, class B>
static inline void krppcu_gtest_eq(const A &a, const B &b, const char *file, int line, const char *expr)
{
	if (!(a == b))
		krppcu_gtest_failed(file, line, expr, (unsigned long long)a, (unsigned long long)b);
}

#define EXPECT_EQ(a, b) krppcu_gtest_eq((a), (b), __FILE__, __LINE__, #a "==" #b)

#define TEST_F(fixture, name)                                                                                        \
	class fixture##_##name##_Test : public fixture {                                                             \
	public:                                                                                                      \
		void TestBody();                                                                                     \
	};                                                                                                           \
	static ::testing::Test *fixture##_##name##_make() { return new fixture##_##name##_Test; }                   \
	static krppcu_gtest_reg fixture##_##name##_reg(#fixture, #name, fixture##_##name##_make);                    \
	void fixture##_##name##_Test::TestBody()

#endif
