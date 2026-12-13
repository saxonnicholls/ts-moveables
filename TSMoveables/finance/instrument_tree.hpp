//
//  instrument_tree.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  A portfolio as a tree of instruments (concurrent/concurrent_tree.hpp): every position, what it hangs from, and
//  the value and the profit of everything, current at every level, while any thread changes any of it.
//
//      using namespace snicholls::instruments;
//      portfolio_tree tree;
//
//      auto fund = *tree.add<portfolio>(1, {});
//      auto usd  = *tree.add<currency>(fund, 840, {.fx = 1.0});
//      auto aud  = *tree.add<currency>(fund, 36,  {.fx = 0.65});               // portfolio currency for one AUD
//      auto bhp  = *tree.add<equity>(aud, 1001, {.quantity = 500, .cost = 44.0, .price = 45.1});
//      auto call = *tree.add<option<equity>>(bhp, 5001, {.quantity = 10, .cost = 1.2, .price = 1.5,
//                                                        .multiplier = 100, .strike = 46, .expiry = 20270618});
//      auto btc  = *tree.add<crypto>(usd, 7001, {.quantity = 2, .cost = 60000, .price = 64000});
//      auto perp = *tree.add<perpetual<crypto>>(btc, 7002, {.quantity = -1, .cost = 64100, .price = 64000});
//
//      tree.update(bhp, [](equity& e) { e.price = 45.6; });    // the call takes the price; BHP, AUD and the fund move
//      tree.update(aud, [](currency& c) { c.fx = 0.66; });     // everything under AUD is valued again
//      portfolio now = tree.read(fund);                        // value, pnl, performance, against its benchmark
//
//      portfolio_tree what_if = tree.clone();                  // a scenario: the same nodes under the same ids,
//      what_if.update(aud, [](currency& c) { c.fx = 0.60; });  // its own tree; the original is not touched and
//      double loss = what_if.read(fund).value - now.value;     // nobody waited
//
//  ------------------------------------------------------------------------------------------------- the shape
//
//      portfolio                                   the root, in the portfolio's currency: its own parent
//        currency                                  a security currency, with its rate to the portfolio's
//          cash
//          equity       -> option, future, warrant, cfd                (shares, ETFs, ADRs)
//          fund                                                         (units of a fund that is not listed)
//          market_index -> option, future -> option                    (the index is held at no quantity)
//          bond         -> option, future -> option
//          reference_rate -> future -> option, swap_on -> option       (a swaption is an
//                                                                       option on a swap)
//          credit       -> swap_on                                      (a name or an index; a default swap)
//          fx_pair      -> forward_on, option, swap_on
//          commodity    -> future -> option, option
//          crypto       -> perpetual, future, option                   (coins and tokens, staked or not)
//
//  A derivative is a kind made from its underlying's kind, so an option on a share, on an index and on a future
//  are three kinds from one template, and each can only be added under what it is written on:
//  option<equity>, option<market_index>, option<future<commodity>>.
//
//  An instrument that is only a reference (an index, a rate, a currency pair) is in the tree at quantity 0: it
//  has a price, which its derivatives take, and no value of its own.
//
//  ----------------------------------------------------------------------------------------------- the columns
//
//  Every holding has the same columns, whatever it is:
//
//      quantity, cost, price, multiplier, accrued         what you set: cost and price in the price's own units;
//                                                         multiplier is the contract size (100 for an option on
//                                                         shares, 0.01 for a bond quoted per 100 of face);
//                                                         accrued is per unit, in price units: a bond's accrued
//                                                         interest, a perpetual's funding, a dividend due
//      fx                                                 from its currency: you do not set it
//      below_value, below_pnl                             what hangs from it adds up to, in its currency
//      local_value, local_pnl                             its own and what hangs from it, in its currency
//      value, pnl                                         the same in the portfolio's currency
//
//  and a derivative has, besides: underlying_price (from what it hangs from), strike, expiry (yyyymmdd), call.
//
//  Value is quantity x multiplier x (price + accrued); profit is quantity x multiplier x (price + accrued - cost).
//  For a future, a forward, a swap, a perpetual and a cfd, set cost as the entry price and the value is the
//  profit: instrument_rules values those kinds at price - cost. Both are converted at the current rate.
//
//  How far a number travels: local_value and local_pnl are summed into each parent and into the currency, and
//  stop there, because adding two currencies means nothing. value and pnl go on to the portfolio.
//
//  A price is what the market says. This header values positions; it does not price them: models are
//  snicholls-core's finance/ (option_pricing.hpp, black76.hpp, bond.hpp, swap.hpp), and their answers are set
//  here as prices.
//
//  Codes (ISIN, CUSIP, SEDOL, RIC, ticker) are not in these rows: they do not change, and a row that is copied on
//  every tick should not carry text. A node's key is the instrument's number; keep the codes in a table of
//  their own under the same number.
//
//  The kinds, their rows and the rules are snicholls-core's (finance/instruments.hpp): nothing in them needs the
//  operating system. This header is the tree of them.
//
//  C++20, with snicholls-core on the include path.
//

#ifndef ts_moveables_instrument_tree_hpp
#define ts_moveables_instrument_tree_hpp

#include <snicholls/core/finance/instruments.hpp>

#include "../concurrent/concurrent_tree.hpp"

namespace snicholls::instruments {

// portfolio, currency, holding, derivative and every kind made from them; position, valued_at_profit_v;
// instrument_rules; portfolio_shape
using namespace snicholls::finance::instruments;

using portfolio_tree = concurrent_tree<portfolio_shape, instrument_rules>;

} // namespace snicholls::instruments

#endif /* ts_moveables_instrument_tree_hpp */
