-- Run with --headless -l. Only the hosted model supplies an alternate package root.
local root = arg[1] or '/var/pkg/store/neovim/cur/files'
local runtime = root .. '/share/nvim/runtime'
assert(vim.env.VIMRUNTIME == runtime, vim.env.VIMRUNTIME)
assert(_VERSION == 'Lua 5.1' and not jit)
assert(vim.version().major == 0 and vim.version().minor == 13 and vim.version().patch == 0)
assert(vim.uv.version_string() == '1.53.0')
for _, lang in ipairs({ 'c', 'diff', 'lua', 'markdown', 'markdown_inline', 'query', 'vim', 'vimdoc' }) do
  assert(vim.treesitter.language.add(lang))
  local parser = vim.treesitter.get_string_parser('', lang)
  assert(parser:parse()[1]:root())
  assert(vim.treesitter.query.get(lang, 'highlights'), lang)
end
-- Markdown sources the HTML filetype and syntax, including XML and VB.
vim.cmd('filetype plugin indent on')
vim.cmd('syntax enable')
vim.bo.filetype = 'markdown'
vim.bo.syntax = 'markdown'
assert(vim.b.current_syntax == 'markdown' and vim.v.errmsg == '', vim.v.errmsg)
vim.cmd('enew!')
print('NVIM lua and parsers ok')

local output
local id = vim.fn.jobstart({ '/bin/sh', '-c', 'read n && echo $((n * 7))' }, {
  stdout_buffered = true,
  on_stdout = function(_, lines)
    output = lines[1]
  end,
})
assert(id > 0)
assert(vim.fn.chansend(id, '6\n') == 2)
assert(vim.fn.jobwait({ id }, 30000)[1] == 0 and output == '42')
print('NVIM job ok')

vim.o.shell = '/bin/sh'
vim.cmd('terminal test -t 0 && test -t 1 && echo NVIM_PTY_OK')
assert(vim.bo.buftype == 'terminal')
assert(vim.wait(30000, function()
  return vim.fn.getline(1) == 'NVIM_PTY_OK'
end), 'missing terminal output')
vim.cmd('bwipeout!')
print('NVIM terminal ok')

-- Exercise core and parser health offline, including deferred checks.
require('vim.health.health')._skip_update_check = true
vim.cmd('checkhealth vim.health vim.treesitter')
assert(vim.wait(60000, function()
  return vim.bo.filetype == 'checkhealth' and not vim.bo.modifiable
end), 'health checks did not finish')
local report = vim.api.nvim_buf_get_lines(0, 0, -1, false)
local optional = {
  ['Graphics protocol: not supported by this terminal.'] = true,
  ['curl not found'] = true,
}
for _, line in ipairs(report) do
  print(line)
  local error = line:match('ERROR (.*)')
  assert(not error or optional[error], line)
end
local text = table.concat(report, '\n')
assert(text:find('$VIMRUNTIME: ' .. runtime, 1, true))
assert(text:find('Treesitter parsers', 1, true) and text:find('ABI:', 1, true))
print('NVIM health ok')
