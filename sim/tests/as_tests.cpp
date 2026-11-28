#include <gtest/gtest.h>

#include "AvellanedaStoikov.h"

namespace {

constexpr double kMid = 10000.0;
constexpr double kTolerance = 1e-3;   

AsQuotes Quote(std::int64_t position, const AvellanedaStoikovParams& params = {}){
    return ComputeAvellanedaStoikov(kMid, position, params);
}

} 

TEST(AvellanedaStoikov, FlatPositionIsCenteredOnTheMid){
    const AsQuotes q = Quote(0);

    EXPECT_DOUBLE_EQ(q.reservation, kMid);
    EXPECT_NEAR(q.spread, 1.3389, kTolerance);
    EXPECT_NEAR(q.bid, 9999.3305, kTolerance);
    EXPECT_NEAR(q.ask, 10000.6695, kTolerance);
    EXPECT_NEAR(kMid - q.bid, q.ask - kMid, 1e-9);   
}

TEST(AvellanedaStoikov, LongPositionShiftsBothQuotesDown){
    const AsQuotes q = Quote(100);

    EXPECT_NEAR(q.reservation, 9999.0, 1e-9);
    EXPECT_NEAR(q.bid, 9998.3305, kTolerance);
    EXPECT_NEAR(q.ask, 9999.6695, kTolerance);
    EXPECT_NEAR(q.spread, Quote(0).spread, 1e-12);   
}

TEST(AvellanedaStoikov, ShortPositionShiftsBothQuotesUp){
    const AsQuotes q = Quote(-100);

    EXPECT_NEAR(q.reservation, 10001.0, 1e-9);
    EXPECT_NEAR(q.bid, 10000.3305, kTolerance);
    EXPECT_NEAR(q.ask, 10001.6695, kTolerance);
}

TEST(AvellanedaStoikov, LongAndShortAreMirrorImages){
    const AsQuotes longQuotes = Quote(150);
    const AsQuotes shortQuotes = Quote(-150);

    EXPECT_NEAR(kMid - longQuotes.reservation, shortQuotes.reservation - kMid, 1e-9);
    EXPECT_NEAR(kMid - longQuotes.ask, shortQuotes.bid - kMid, 1e-9);
}

TEST(AvellanedaStoikov, ShiftIsLinearInPosition){
    const double step1 = Quote(0).reservation - Quote(100).reservation;
    const double step2 = Quote(100).reservation - Quote(200).reservation;

    EXPECT_NEAR(step1, 1.0, 1e-9);
    EXPECT_NEAR(step1, step2, 1e-9);
}

TEST(AvellanedaStoikov, ShiftScalesWithVarianceAndHorizon){
    AvellanedaStoikovParams params;
    params.sigma = 2.0;                              
    EXPECT_NEAR(Quote(100, params).reservation, 9996.0, 1e-9);

    params = AvellanedaStoikovParams{};
    params.horizon = 3.0;                            
    EXPECT_NEAR(Quote(100, params).reservation, 9997.0, 1e-9);
}

TEST(AvellanedaStoikov, SpreadTendsToTwoOverKWhenGammaTendsToZero){
    AvellanedaStoikovParams params;
    params.gamma = 1e-6;  

    EXPECT_NEAR(Quote(0, params).spread, 2.0 / params.k, 1e-5);
}

TEST(AvellanedaStoikov, ZeroGammaDoesNotDivideByZero){
    AvellanedaStoikovParams params;
    params.gamma = 0.0;
    const AsQuotes q = Quote(100, params);

    EXPECT_TRUE(std::isfinite(q.spread));
    EXPECT_NEAR(q.spread, 2.0 / params.k, 1e-9);
    EXPECT_NEAR(q.reservation, kMid, 1e-9);         
}

TEST(AvellanedaStoikov, BidIsAlwaysBelowAsk){
    for(std::int64_t position = -200; position <= 200; position += 50){
        const AsQuotes q = Quote(position);
        EXPECT_LT(q.bid, q.ask) << "position " << position;
    }
}