" The line after the start of a block goes in by two, the one after ret, break or continue comes out again.
if exists("b:did_indent")
  finish
endif
let b:did_indent = 1
setlocal indentexpr=HuzIndent(v:lnum) indentkeys=!^F,o,O
let b:undo_indent = "setlocal indentexpr< indentkeys<"

if exists("*HuzIndent")
  finish
endif

" The line without its comment, texts, and what is in brackets. @ stands for a pair of parentheses.
function! s:Plain(text) abort
  let s = substitute(a:text, '"\%(\\.\|[^"\\]\)*"', 'T', 'g')
  let s = substitute(s, '''\%(\\x\x\x\|\\.\|[^''\\]\)''', 'B', 'g')
  let s = substitute(s, '#.*', '', '')
  let was = ''
  while was !=# s
    let was = s
    let s = substitute(s, '([^()[\]{}]*)', '@', 'g')
    let s = substitute(s, '\[[^()[\]{}]*\]\|{[^()[\]{}]*}', '', 'g')
  endwhile
  return s
endfunction

function! HuzIndent(lnum) abort
  " Where a block ends is nowhere else than in the indentation, so = leaves lines as they are.
  if mode() !~# '^[iR]' && getline(a:lnum) =~# '\S'
    return -1
  endif
  let before = prevnonblank(a:lnum - 1)
  if before == 0
    return 0
  endif
  let s = s:Plain(getline(before))
  let was = indent(before)
  let around = before
  while around > 0 && (indent(around) >= was || getline(around) !~# '\S')
    let around -= 1
  endwhile
  let case = around > 0 && s:Plain(getline(around)) =~# '\<pick\>[^:]*$'
  let head = '^\s*\%(\%(inline\s\+\)\=fun\|\%(\%(par\|gpu\)\s\+\)\=for\|if\|elif\|while\|test\|kind\|rec\|extern\)\>'
  let one_line = '\%(:=\@!\|[.:=<>!]\@1<!==\@!\)\|^\s*\%(rec\s\+\w\+\s*@\|extern\>.*\<fun\>\)'
  if s =~# '[([{][^)\]}]*$' || s =~# '^\s*else\s*$' || s =~# '\<pick\>[^:]*$' || (case || s =~# head) && s !~# one_line
    return was + shiftwidth()
  endif
  return s =~# '^\s*\%(ret\|break\|continue\)\>' ? max([was - shiftwidth(), 0]) : was
endfunction
