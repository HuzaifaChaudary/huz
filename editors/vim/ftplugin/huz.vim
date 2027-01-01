" Settings for huz files: comments, indentation, :make shows the mistakes, gq formats.
if exists("b:did_ftplugin")
  finish
endif
let b:did_ftplugin = 1

setlocal expandtab shiftwidth=2 softtabstop=2 tabstop=2
setlocal commentstring=#\ %s comments=:# formatoptions-=t formatoptions+=croql
setlocal suffixesadd=.huz include=^use\\s
setlocal makeprg=huz\ check\ %:S errorformat=%f:%l:%c:\ error:\ %m,%-G%.%#
let b:undo_ftplugin = "setlocal expandtab< shiftwidth< softtabstop< tabstop< commentstring< comments< formatoptions< suffixesadd< include< makeprg< errorformat<"
