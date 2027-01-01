\set ECHO all
SET client_encoding = utf8;

-- 期待値は辞書の形式ごとに用意している。
--   dictionary.out   : IPA辞書
--   dictionary_1.out : UniDic
SELECT type, format, words > 0 AS has_words FROM ja_dictionary_info();

-- サーバ上のパスを含むため、一般ユーザーには公開しない。
SELECT has_function_privilege('public', 'ja_dictionary_info()', 'execute');

-- 読みが同じでも異なる単語は区別する。
SELECT to_tsvector('japanese', '橋を渡って走った') @@ to_tsquery('japanese', '橋') AS same,
       to_tsvector('japanese', '橋を渡って走った') @@ to_tsquery('japanese', '箸') AS homophone;

-- 代名詞、形式名詞、記号、フィラーは無視する。
SELECT s
  FROM regexp_split_to_table(to_tsvector('japanese',
		'えーと、彼は、これを調べることができるはずだ。静かなようです。')::text, ' ') AS t(s)
 ORDER BY s COLLATE "C";

-- 漢字で書かれた名詞は無視しない。
SELECT to_tsvector('japanese', '物と事') @@ to_tsquery('japanese', '物') AS mono;

-- 英字1文字やギリシャ文字の読みは無視しない。
SELECT q, to_tsvector('japanese', '用紙はB4です。ベータ版を公開') @@ to_tsquery('japanese', q) AS found
  FROM unnest(ARRAY['A4', 'B4', 'アルファ版', 'ベータ版']) AS q;

-- UniDic の「駅」は、引用符で囲まれたカンマを含む列を持つ。
SELECT furigana('駅で本を読む。');
SELECT * FROM ja_analyze('駅で本を読んだ。');

-- 強調表示
SELECT ts_headline('japanese', '駅で本を読んだ。', to_tsquery('japanese', '読む'));

-- 未知語
SELECT word, type, basic, ruby, pronounce FROM ja_analyze('ヌメロポヌス');
