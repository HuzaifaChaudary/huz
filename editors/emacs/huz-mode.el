;;; huz-mode.el --- Colours, indentation and mistakes for the language huz -*- lexical-binding: t -*-

;; URL: https://github.com/HuzaifaChaudary/huz
;; Package-Requires: ((emacs "27.1"))
;; SPDX-License-Identifier: MIT

;;; Commentary:

;; (add-to-list 'load-path "/path/to/huz/editors/emacs")
;; (require 'huz-mode)
;;
;; M-x compile shows the mistakes that `huz check' finds.  tests/editors/run.py compares the words below with
;; those of the compiler.

;;; Code:

(require 'compile)

(defgroup huz nil "Support for the language huz." :group 'languages)
(defcustom huz-program "huz" "The compiler: a name that is found in the path, or a whole path." :type 'string)
(defcustom huz-indent 2 "Spaces for each block." :type 'integer :safe #'integerp)

(defconst huz--words
  '("and" "box" "break" "check" "const" "continue" "copy" "elif" "else" "for" "fun" "if" "in" "inline" "kind" "not" "or"
    "own" "pick" "put" "rec" "ret" "rev" "say" "test" "then" "use" "while"))
(defconst huz--types
  '("bool" "f32" "f64" "i16" "i32" "i64" "i8" "int" "ptr" "str" "u16" "u32" "u64" "u8"))
(defconst huz--functions
  '("abs" "args" "atan2" "bits" "ceil" "clock" "clz" "cos" "ctz" "exit" "exp" "floor" "from_bits" "hash" "input" "log"
    "max" "min" "mulhi" "must" "panic" "popcount" "pow" "read" "sin" "sqrt" "swap" "tan" "trunc" "write"))

(defconst huz--colours
  `(("\\.\\([a-z_][A-Za-z0-9_]*\\)(" 1 font-lock-function-name-face)
    ("\\.\\([A-Za-z_][A-Za-z0-9_]*\\)" 1 'default)
    ("\\_<fun +\\([A-Za-z_][A-Za-z0-9_]*\\)" 1 font-lock-function-name-face)
    ("\\_<\\(?:rec\\|kind\\) +\\([A-Za-z_][A-Za-z0-9_]*\\)" 1 font-lock-type-face)
    (,(concat "\\_<" (regexp-opt huz--words t) "\\_>") 1 font-lock-keyword-face)
    ;; These words are names elsewhere.
    ("\\_<\\(par\\|gpu\\) +for\\_>" 1 font-lock-keyword-face)
    ("\\_<\\(by\\) +\\(?:[-~][^ ]\\|[(A-Za-z0-9_]\\)" 1 font-lock-keyword-face)
    ("\\_<\\(spawn\\) +[A-Za-z_.]+(" 1 font-lock-keyword-face)
    ("\\_<\\(extern\\) +\\(?:\"\\|fun\\_>\\)" 1 font-lock-keyword-face)
    ("\\_<\\(?:true\\|false\\|none\\)\\_>" . font-lock-constant-face)
    (,(regexp-opt huz--types 'symbols) . font-lock-type-face)
    (,(concat "\\_<" (regexp-opt huz--functions t) "(") 1 font-lock-builtin-face)
    ("\\_<[A-Z][A-Z0-9_]+\\_>" . font-lock-constant-face)
    ("\\_<[A-Z][A-Za-z0-9_]*\\_>" . font-lock-type-face)
    ("\\_<\\([a-z_][A-Za-z0-9_]*\\)(" 1 font-lock-function-name-face)
    ("[])A-Za-z0-9_]\\(!\\)\\(?:[^=]\\|$\\)" 1 font-lock-warning-face)
    ("\\_<[a-z_][A-Za-z0-9_]*\\(?:, [a-z_][A-Za-z0-9_]*\\)* := " (0 nil))))

(defvar huz-mode-syntax-table
  (let ((table (make-syntax-table)))
    (modify-syntax-entry ?_ "_" table)
    (modify-syntax-entry ?# "<" table)
    (modify-syntax-entry ?\n ">" table)
    (modify-syntax-entry ?\" "." table) ; huz--texts marks where a text starts and ends
    (modify-syntax-entry ?\' "." table)
    (modify-syntax-entry ?\\ "." table)
    (dolist (c '(?+ ?- ?* ?/ ?% ?& ?| ?^ ?~ ?< ?> ?= ?! ?? ?. ?: ?,)) (modify-syntax-entry c "." table))
    table))

(defun huz--text-end ()
  "Go from behind a quote to the one that ends the text, or to the line end.
A text may hold values in braces, and these may hold texts."
  (let ((stack '(text)))
    (while (and stack (not (eolp)))
      (let ((c (char-after)))
        (cond ((eq (car stack) 'text)
               (cond ((eq c ?\\) (unless (eq (1+ (point)) (line-end-position)) (forward-char)))
                     ((eq c ?\") (pop stack))
                     ((eq c ?{) (push 'value stack))))
              ((eq c ?\") (push 'text stack))
              ((eq c ?{) (push 'value stack))
              ((eq c ?}) (pop stack)))
        (when stack (forward-char))))))

(defun huz--texts (start end)
  "Mark texts and bytes between START and END for the colours."
  (goto-char start)
  (beginning-of-line)
  (while (re-search-forward "[\"'#]" end t)
    (let ((from (1- (point))))
      (pcase (char-after from)
        (?# (end-of-line))
        (?' (when (looking-at "\\(?:\\\\x[0-9A-Fa-f][0-9A-Fa-f]\\|\\\\.\\|[^'\\\n]\\)\\('\\)")
              (put-text-property from (1+ from) 'syntax-table (string-to-syntax "|"))
              (put-text-property (match-beginning 1) (match-end 1) 'syntax-table (string-to-syntax "|"))
              (goto-char (match-end 0))))
        (_ (huz--text-end)
           (put-text-property from (1+ from) 'syntax-table (string-to-syntax "|"))
           (unless (and (eobp) (not (eq (char-before) ?\")))
             (put-text-property (point) (1+ (point)) 'syntax-table (string-to-syntax "|"))
             (forward-char)))))))

(defun huz--opens-block-p ()
  "Does the line at point open a block?"
  (save-excursion
    (let ((end (line-end-position)) (plain ""))
      (back-to-indentation)
      (let ((first (current-column)))
        ;; The line without its comment, texts, and what is in brackets.  @ stands for a pair of parentheses.
        (while (< (point) end)
          (syntax-propertize end)
          (let ((c (char-after)))
            (cond ((eq c ?#) (goto-char end))
                  ((eq (car (syntax-after (point))) 15) (condition-case nil (forward-sexp) (error (goto-char end))))
                  ((memq c '(?\( ?\[ ?{))
                   (when (eq c ?\() (setq plain (concat plain "@")))
                   (let ((here (point)))
                     (condition-case nil (forward-sexp) (error (goto-char end) (setq plain (concat plain "("))))
                     (when (or (> (point) end) (= (point) here)) (goto-char end) (setq plain (concat plain "(")))))
                  (t (setq plain (concat plain (string c))) (forward-char)))))
        (let ((case-fold-search nil)
              (one-line (string-match-p "\\(?:^\\|[^.:=<>!]\\)\\(?::\\|=\\)\\(?:[^=]\\|$\\)" plain)))
          (or (string-match-p "($" plain)
              (string-match-p "\\`else *\\'" plain)
              (string-match-p "\\_<pick\\_>[^:]*\\'" plain)
              (and (not one-line)
                   (or (string-match-p
                        "\\`\\(?:\\(?:inline +\\)?fun\\|\\(?:\\(?:par\\|gpu\\) +\\)?for\\|if\\|elif\\|while\\|test\\|kind\\|rec +[A-Za-z_0-9]+ *\\'\\|extern *\\'\\)"
                        plain)
                       (huz--in-pick-p first)))))))))

(defun huz--in-pick-p (column)
  "Is the line at point, which starts at COLUMN, a case of a `pick'?"
  (save-excursion
    (let (found)
      (while (and (not found) (zerop (forward-line -1)))
        (back-to-indentation)
        (when (and (not (eolp)) (< (current-column) column)) (setq found t)))
      (and found (looking-at "[^#\n]*\\_<pick\\_>[^:\n]*$")))))

(defun huz-indent-line ()
  "Indent like the line above, deeper after the start of a block.
Pressed again: one block less."
  (interactive)
  (let* ((old (current-indentation))
         (new (save-excursion
                (beginning-of-line)
                (skip-chars-backward " \t\n")
                (if (bobp) 0
                  (+ (current-indentation)
                     (cond ((huz--opens-block-p) huz-indent)
                           ((save-excursion (back-to-indentation) (looking-at "\\(?:ret\\|break\\|continue\\)\\_>")) (- huz-indent))
                           (t 0))))))
         (column (if (eq this-command last-command) (if (>= old huz-indent) (- old huz-indent) new) new)))
    (if (<= (current-column) old)
        (indent-line-to (max 0 column))
      (save-excursion (indent-line-to (max 0 column))))))

;;;###autoload
(define-derived-mode huz-mode prog-mode "huz"
  "Major mode for the language huz."
  (setq-local comment-start "# "
              comment-start-skip "#+ *"
              font-lock-defaults '(huz--colours)
              syntax-propertize-function #'huz--texts
              indent-line-function #'huz-indent-line
              electric-indent-inhibit t ; where a block ends is nowhere else than in the indentation
              indent-tabs-mode nil
              tab-width huz-indent
              imenu-generic-expression '((nil "^\\(?:inline +\\)?fun +\\([A-Za-z_0-9]+\\)" 1)
                                         ("Types" "^\\(?:rec\\|kind\\) +\\([A-Za-z_0-9]+\\)" 1)
                                         ("Constants" "^const +\\([A-Za-z_0-9]+\\)" 1)
                                         ("Tests" "^test +\"\\([^\"\n]*\\)" 1)))
  (when buffer-file-name
    (setq-local compile-command (concat huz-program " check " (shell-quote-argument (file-name-nondirectory buffer-file-name))))))

;;;###autoload
(add-to-list 'auto-mode-alist '("\\.huz\\'" . huz-mode))

(provide 'huz-mode)
;;; huz-mode.el ends here
