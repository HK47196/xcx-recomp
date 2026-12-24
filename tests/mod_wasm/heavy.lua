-- Takes over half the steps the Lua mods share at an event: of two of these the second misses it, and is not stopped for that.
return {
  init = function() end,
  shutdown = function() end,
  events = {['host.started'] = function() end, ['game.enemy.defeated'] = function(e) local n = 0 for i = 1, 8000 do n = n + 1 end host.action.give(1, n % 100, 1) end},
}
