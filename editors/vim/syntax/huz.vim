" Colours for huz in Vim and Neovim. tests/editors/run.py compares the words with those of the compiler.
if exists("b:current_syntax")
  finish
endif

syn keyword huzConditional if then elif else pick
syn keyword huzRepeat while for rev
syn keyword huzStatement ret break continue
syn keyword huzKeyword say put check copy box
syn keyword huzInclude use
syn keyword huzOperator and or not in
syn keyword huzModifier own inline
syn keyword huzFunctionWord fun nextgroup=huzFunctionName skipwhite
syn keyword huzTypeWord rec kind nextgroup=huzTypeName skipwhite
syn keyword huzStorage const test
syn keyword huzConstant none
syn keyword huzBoolean true false
syn keyword huzType int i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 bool str ptr

" These words are names elsewhere.
syn match huzRepeat /\<\%(par\|gpu\)\ze\s\+for\>/
syn match huzRepeat /\<by\ze\s\+\%(\%(and\|else\|in\|or\|then\)\>\)\@!\%([-~]\S\|[0-9A-Za-z_(]\)/
syn match huzKeyword /\<spawn\ze\s\+\%(\%(and\|by\|else\|in\|or\|then\)\>\)\@!\h/
syn match huzModifier /\<extern\ze\s\+\%("\|fun\>\)/

syn match huzFunctionName /\h\w*/ contained
syn match huzTypeName /\<[A-Z]\w*\>/
syn match huzBig /\<[A-Z][A-Z0-9_]\+\>(\@!/
syn match huzCall /\<[a-z_]\w*\ze(/
syn match huzBuiltin /\<\%(abs\|args\|atan2\|bits\|ceil\|clock\|clz\|cos\|ctz\|exit\|exp\|floor\|from_bits\|hash\|input\|log\|max\|min\|mulhi\|must\|panic\|popcount\|pow\|read\|sin\|sqrt\|swap\|tan\|trunc\|write\)\ze(/
syn match huzMember /\.\h\w*/
syn match huzMethod /\.\h\w*\ze(/
syn match huzChange /[0-9A-Za-z_)\]]\@1<=!=\@!/

syn match huzNumber /\<\d[0-9_]*\>/
syn match huzNumber /\<0x[0-9A-Fa-f_]\+\>/
syn match huzNumber /\<0b[01_]\+\>/
syn match huzNumber /\<0o[0-7_]\+\>/
syn match huzFloat /\%(\%(\.\.\)\@2<=\|\.\@1<!\)\<\d[0-9_]*\.\d[0-9_]*\%([eE][-+]\=\d\+\)\=\>/
syn match huzFloat /\%(\%(\.\.\)\@2<=\|\.\@1<!\)\<\d[0-9_]*[eE][-+]\=\d\+\>/

syn match huzEscape /\\\%([ntr0\\"'{}]\|x\x\x\)/ contained
syn match huzByte /'\%(\\x\x\x\|\\[ntr0\\"'{}]\|[^'\\]\)'/ contains=huzEscape
" A text ends on its line, and so does a value in it, which may hold texts and braces itself. They leave the line end
" alone, so that those around them see it, too.
syn region huzText start=/"/ end=/"/ end=/\n/me=s-1 oneline contains=huzEscape,huzValue
syn region huzValue matchgroup=huzEscape start=/{/ end=/\%(:\s*\.\d\+\s*\)\=}/ end=/\n/me=s-1 oneline contained contains=@huzCode,huzBraces
syn region huzBraces start=/{/ end=/}/ end=/\n/me=s-1 oneline contained transparent contains=@huzCode,huzBraces

syn match huzComment /#.*/ contains=huzTodo,@Spell
syn keyword huzTodo TODO FIXME XXX contained

syn cluster huzCode contains=huzConditional,huzRepeat,huzKeyword,huzOperator,huzConstant,huzBoolean,huzType,huzFunctionWord,huzTypeName,huzBig,huzCall,huzBuiltin,huzMember,huzMethod,huzChange,huzNumber,huzFloat,huzByte,huzText

hi def link huzConditional Conditional
hi def link huzRepeat Repeat
hi def link huzStatement Statement
hi def link huzKeyword Keyword
hi def link huzInclude Include
hi def link huzOperator Operator
hi def link huzModifier StorageClass
hi def link huzFunctionWord Keyword
hi def link huzTypeWord Structure
hi def link huzStorage StorageClass
hi def link huzConstant Constant
hi def link huzBoolean Boolean
hi def link huzType Type
hi def link huzTypeName Type
hi def link huzBig Constant
hi def link huzFunctionName Function
hi def link huzCall Function
hi def link huzMethod Function
hi def link huzBuiltin Special
hi def link huzChange StorageClass
hi def link huzNumber Number
hi def link huzFloat Float
hi def link huzEscape SpecialChar
hi def link huzByte Character
hi def link huzText String
hi def link huzComment Comment
hi def link huzTodo Todo

let b:current_syntax = "huz"
