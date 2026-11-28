More realistic market simulation : 
Requoting after a price jump. In a real market, when the price moves, liquidity providers cancel their orders and repost new ones within milliseconds. Here, orders remain fixed until they expire. The mechanism to add: after each price jump, each resting noise order is cancelled with probability p, after a random reaction delay, and then replaced by a new order on the same side, around the new price.

For now, this is controlled by modulating the meanLifetimeSec of orders placed by NoiseTraders, the sorter it is the more reactive the market. 