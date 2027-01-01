/*
 * textsearch_ja.c
 */
#include "postgres.h"

#include "access/heapam.h"

#if PG_VERSION_NUM >= 90300
#include "access/htup_details.h"
#endif

#include "catalog/pg_type.h"
#include "funcapi.h"
#include "mb/pg_wchar.h"
#include "tsearch/ts_public.h"
#include "tsearch/ts_utils.h"
#include "utils/builtins.h"

#include "textsearch_ja.h"
#include <mecab.h>
#include "pgut/pgut-be.h"

PG_MODULE_MAGIC;

/*
 * 日本語単語を含む可能性のあるデフォルトパーサの単語
 */
#define WORD_T			2	/* Word, all letters */
#define NUMWORD			3	/* Word, letters and digits */
#define NUMPARTHWORD	9	/* Hyphenated word part, letters and digits */
#define PARTHWORD		10	/* Hyphenated word part, all letters */
#define NUMHWORD		15	/* Hyphenated word, letters and digits */
#define HWORD			17	/* Hyphenated word, all letters */

#define IS_JWORD(t)	( \
	(t) == WORD_T || (t) == NUMWORD || (t) == NUMPARTHWORD || \
	(t) == PARTHWORD || (t) == NUMHWORD || (t) == HWORD)

/* 空白 */
#define SPACE			12	/* Space symbols */

/*
 * DictFormat - MeCab 辞書の素性の並び.
 *
 * 先頭の6列 (品詞, 品詞細分類1-3, 活用型, 活用形) の意味は IPA辞書と UniDic で
 * 共通だが、それより後ろは辞書によって異なる.
 */
typedef struct DictFormat
{
	const char *name;
	int			basic;		/* 基本形 */
	int			ruby;		/* ルビ */
	int			pronounce;	/* 発音 */
} DictFormat;

static const DictFormat	FORMAT_IPADIC = { "ipadic", 6, 7, 8 };
static const DictFormat	FORMAT_UNIDIC = { "unidic", 10, 20, 9 };

#define NUM_POS			6	/* 辞書によらず共通の列の数 */
#define NUM_ANALYZE		10	/* ja_analyze の列の数 */
#define NUM_DICT_INFO	5	/* ja_dictionary_info の列の数 */

#define SEPARATOR_CHAR	'\v'

/*
 * ts_ja_parser - 解析中のテキストを保存する.
 */
typedef struct ts_ja_parser
{
	StringInfoData		str;
	const mecab_node_t *node;		/* japanese parser */
	Datum				ascprs;		/* ascii word parser */
	const char		   *ja_pos;
} ts_ja_parser;

PG_FUNCTION_INFO_V1(ts_ja_start);
PG_FUNCTION_INFO_V1(ts_ja_gettoken);
PG_FUNCTION_INFO_V1(ts_ja_end);
PG_FUNCTION_INFO_V1(ts_ja_lexize);
PG_FUNCTION_INFO_V1(ja_analyze);
PG_FUNCTION_INFO_V1(ja_normalize);
PG_FUNCTION_INFO_V1(ja_wakachi);
PG_FUNCTION_INFO_V1(furigana);
PG_FUNCTION_INFO_V1(hiragana);
PG_FUNCTION_INFO_V1(katakana);
PG_FUNCTION_INFO_V1(ja_dictionary_info);

extern void PGDLLEXPORT _PG_init(void);
extern void PGDLLEXPORT _PG_fini(void);
extern Datum PGDLLEXPORT ts_ja_start(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ts_ja_gettoken(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ts_ja_end(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ts_ja_lexize(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ja_analyze(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ja_normalize(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ja_wakachi(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT furigana(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT hiragana(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT katakana(PG_FUNCTION_ARGS);
extern Datum PGDLLEXPORT ja_dictionary_info(PG_FUNCTION_ARGS);

static const DictFormat *detect_format(mecab_t *mecab);
static const char *next_field(const char *csv, const char **t, int *tlen);
static bool	has_field(const mecab_node_t *node, int n);
static bool	feature(const mecab_node_t *node, int n, const char **t, int *tlen);
static void	normalize(StringInfo dst, const char *src, size_t srclen, append_t append);
static char *lexize(const char *str, size_t len);
static bool	is_formal_noun(const mecab_node_t *node);
static bool	ignore(const mecab_node_t *node);
static void appendString(StringInfo dst, const unsigned char *src, int srclen);

/* mecab */
static mecab_t	   *_mecab;

/*
 * mecab_assert - 失敗したら終了.
 */
#define mecab_assert(expr) \
	if (expr); else \
		ereport(ERROR, \
			(errcode(ERRCODE_EXTERNAL_ROUTINE_EXCEPTION), \
			 errmsg("mecab: %s", mecab_strerror(_mecab))))

/* 使用中の辞書の形式. 接続ごとに、最初に使うときに一度だけ判別する. */
static const DictFormat *dict_format = NULL;

/*
 * mecab_acquire - 辞書とDBのエンコーディングが異なる場合や、
 * 辞書の形式が分からない場合はエラーにする.
 */
static mecab_t *
mecab_acquire(void)
{
	if (dict_format == NULL)
	{
		const mecab_dictionary_info_t *dict = mecab_dictionary_info(_mecab);
		int		encoding = pg_char_to_encoding(dict->charset);

		if (encoding != GetDatabaseEncoding())
		{
			ereport(ERROR,
				(errcode(ERRCODE_EXTERNAL_ROUTINE_EXCEPTION),
				errmsg("mecab: encoding mismatch (db=%s, mecab=%s)",
					GetDatabaseEncodingName(), dict->charset)));
		}

		dict_format = detect_format(_mecab);
	}

	return _mecab;
}

/*
 * field_equals - n番目の列が指定した文字列と一致するか?
 */
static bool
field_equals(const mecab_node_t *node, int n, const char *str)
{
	const char *t;
	int			tlen;

	return feature(node, n, &t, &tlen) &&
		tlen == strlen(str) && memcmp(t, str, tlen) == 0;
}

/*
 * detect_format - 辞書の形式を判別する.
 *
 * MeCab は素性の各列の意味を教えてくれないため、どの辞書にも必ず含まれる
 * 助詞「の」を解析し、基本形「の」とルビ「ノ」が想定した列にあるかで判別する.
 * 想定外の並びのまま処理を続けると誤った単語を索引に登録してしまうので、
 * 判別できない場合はエラーにする.
 */
static const DictFormat *
detect_format(mecab_t *mecab)
{
	static const DictFormat *const formats[] = { &FORMAT_IPADIC, &FORMAT_UNIDIC };
	int					nformats = lengthof(formats);
	const char		   *no;			/* の */
	const char		   *no_kana;	/* ノ */
	const mecab_node_t *node;
	int					i;

	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		no = "\343\201\256";
		no_kana = "\343\203\216";
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		no = "\244\316";
		no_kana = "\245\316";
		nformats = 1;	/* UniDic は UTF-8 のみ対応 */
		break;
	default: /* not supported */
		return &FORMAT_IPADIC;
	}

	node = mecab_sparse_tonode(mecab, no);
	mecab_assert(node);
	while (node->stat == MECAB_BOS_NODE && node->next != NULL)
		node = node->next;

	/*
	 * ユーザー辞書に「の」があると、最良解がそちらになることがあるため、
	 * 同じ位置から始まるほかの候補も調べる. MeCab はユーザー辞書の候補を
	 * システム辞書の候補より前に並べるので、最良解から後ろをたどればよい.
	 */
	for (; node != NULL; node = node->bnext)
	{
		for (i = 0; i < nformats; i++)
		{
			if (field_equals(node, formats[i]->basic, no) &&
				field_equals(node, formats[i]->ruby, no_kana) &&
				field_equals(node, formats[i]->pronounce, no_kana))
				return formats[i];
		}
	}

	ereport(ERROR,
		(errcode(ERRCODE_EXTERNAL_ROUTINE_EXCEPTION),
		errmsg("mecab: unsupported dictionary format"),
		/* サーバ上のパスは、一般ユーザーには見せない. */
		errdetail_log("Dictionary file is \"%s\".",
			mecab_dictionary_info(mecab)->filename),
		errhint("IPADIC-compatible dictionaries and UniDic are supported.")));
	return NULL;	/* keep compiler quiet */
}

/*
 * _PG_init - DLL ロード時に呼ばれる. mecab を初期化する.
 */
void
_PG_init(void)
{
	if (_mecab == NULL)
	{
		int			argc = 3;
		char	   *argv[] = { "mecab", "-O", "wakati" };
		_mecab = mecab_new(argc, argv);
		mecab_assert(_mecab);
	}
}

/*
 * _PG_init - DLL アンロード時に呼ばれる. mecab を破棄する.
 */
void
_PG_fini(void)
{
	if (_mecab != NULL)
	{
		mecab_destroy(_mecab);
		_mecab = NULL;
	}
}

/*
 * ts_ja_start - パーサを初期化する.
 */
Datum
ts_ja_start(PG_FUNCTION_ARGS)
{
	mecab_t			   *mecab = mecab_acquire();
	char			   *input = (char *) PG_GETARG_POINTER(0);
	int					len	= PG_GETARG_INT32(1);
	ts_ja_parser	   *parser;

	parser = (ts_ja_parser *) palloc(sizeof(ts_ja_parser));
	initStringInfo(&parser->str);
	normalize(&parser->str, input, len, appendString);

	/* Replace input text to the normalized text. */
	input = parser->str.data;
	len = parser->str.len;

	/*
	 * XXX: ts_ja_xxx の呼び出しがオーバーラップしてもよいよう
	 * node をコピーすべきかもしれない.
	 */
	parser->node = mecab_sparse_tonode2(mecab, input, len);
	mecab_assert(parser->node);

	/* 英数字文字列の解析のため、デフォルトパーサも初期化する. */
	parser->ascprs = DirectFunctionCall2(
		prsd_start, CStringGetDatum(input), Int32GetDatum(len));
	parser->ja_pos = NULL;

    PG_RETURN_POINTER(parser);
}

static const mecab_node_t *
ja_gettoken(ts_ja_parser *parser)
{
	const mecab_node_t *result;

	for (; parser->node != NULL; parser->node = parser->node->next)
	{
		/* 文頭, 文末は無視. */
		switch (parser->node->stat)
		{
		case MECAB_BOS_NODE:
		case MECAB_EOS_NODE:
			continue;
		}

		result = parser->node;
		parser->node = parser->node->next;
		return result;
	}

	return NULL;	/* 末尾 */
}

/*
 * FIXME: グローバル変数 current_node 経由で処理中の node を渡すのは非常に危険
 * なのだが、他に ts_headline に対応する方法が無いので仕方なくこの方法を取っている.
 * この方式だと、ts_debug() が期待通りに動作しない問題がある.
 */
static const mecab_node_t *current_node;

Datum
ts_ja_gettoken(PG_FUNCTION_ARGS)
{
	ts_ja_parser   *parser = (ts_ja_parser *) PG_GETARG_POINTER(0);
	const char	  **t = (const char **) PG_GETARG_POINTER(1);
	int			   *tlen  = (int *) PG_GETARG_POINTER(2);
	int				lextype;
	const char	   *skip;
	const mecab_node_t *node;

	current_node = NULL;

	if (parser->ja_pos == NULL)
	{
		for (;;)
		{
			lextype = DatumGetInt32(DirectFunctionCall3(
				prsd_nexttoken, parser->ascprs,
				PointerGetDatum(t), PointerGetDatum(tlen)));

			if (lextype == 0)
			{
				/* 解析完了 */
				PG_RETURN_INT32(0);
			}
			else if (lextype == SPACE && *tlen > 0 && **t == SEPARATOR_CHAR)
			{
				/* ダミーセパレータは無視する. */
				continue;
			}
			else if (IS_JWORD(lextype))
			{
				/* 日本語単語の場合は、MeCabでの解析を行う. */
				skip = *t;
				parser->ja_pos = *t + *tlen;
				break;
			}
			else
			{
				/* ASCII単語の場合は、ASCIIパーサの結果をそのまま返す. */
				parser->ja_pos = NULL;
				PG_RETURN_INT32(lextype);
			}
		}
	}
	else
		skip = NULL;

	do
	{
		node = ja_gettoken(parser);
		if (node == NULL)
			PG_RETURN_INT32(0);
	} while (node->surface < skip);

	/* 無視する品詞は blank 扱い. */
	if (ignore(node))
		lextype = SPACE;
	else
		lextype = WORD_T;

	*t = node->surface;
	*tlen = node->length;
	if (*t + *tlen >= parser->ja_pos)
		parser->ja_pos = NULL;

	current_node = node;

	PG_RETURN_INT32(lextype);
}

/*
 * ts_ja_end - メモリの解放.
 */
Datum
ts_ja_end(PG_FUNCTION_ARGS)
{
	ts_ja_parser *parser = (ts_ja_parser *) PG_GETARG_POINTER(0);

	current_node = NULL;

	DirectFunctionCall1(prsd_end, parser->ascprs);

	pfree(parser->str.data);
	pfree(parser);

	PG_RETURN_VOID();
}

Datum
ts_ja_lexize(PG_FUNCTION_ARGS)
{
	const char *t = (char *) PG_GETARG_POINTER(1);
	int			tlen = PG_GETARG_INT32(2);
	TSLexeme   *res = palloc0(sizeof(TSLexeme) * 2);

	if (current_node)
		feature(current_node, dict_format->basic, &t, &tlen);

	res[0].lexeme = lexize(t, tlen);

	PG_RETURN_POINTER(res);
}

#define make_text(s, ln) \
	PointerGetDatum(cstring_to_text_with_len((s), (ln)))

/*
 * ja_analyze - 文字を形態素解析する.
 */
Datum
ja_analyze(PG_FUNCTION_ARGS)
{
	mecab_t			   *mecab = mecab_acquire();
	FuncCallContext	   *funcctx;
	List			   *tuples;
	HeapTuple			tuple;
	HeapTuple			result;

	if (SRF_IS_FIRSTCALL())
	{
		text			   *txt = PG_GETARG_TEXT_PP(0);
		const mecab_node_t *node;
		TupleDesc			tupdesc;

		if (get_call_result_type(fcinfo, NULL, &tupdesc) != TYPEFUNC_COMPOSITE)
			elog(ERROR, "return and sql tuple descriptions are incompatible");

		node = mecab_sparse_tonode2(mecab,
				VARDATA_ANY(txt), VARSIZE_ANY_EXHDR(txt));
		mecab_assert(node);

		funcctx = SRF_FIRSTCALL_INIT();

		tuples = NIL;
		for (; node != NULL; node = node->next)
		{
			int				i;
			Datum			values[NUM_ANALYZE];
			bool			nulls[NUM_ANALYZE] = { 0 };
			const int		columns[] = {
				dict_format->basic,
				dict_format->ruby,
				dict_format->pronounce
			};

			MemoryContext	ctx;

			/* 文頭, 文末は無視. */
			switch (node->stat)
			{
			case MECAB_BOS_NODE:
			case MECAB_EOS_NODE:
				continue;
			}

			/* 単語 */
			values[0] = make_text(node->surface, node->length);

			/* 品詞と活用 */
			for (i = 0; i < NUM_POS; i++)
			{
				const char *t;
				int			tlen;

				if (feature(node, i, &t, &tlen))
					values[i + 1] = make_text(t, tlen);
				else
					nulls[i + 1] = true;
			}

			/* 基本形, ルビ, 発音 */
			for (i = 0; i < lengthof(columns); i++)
			{
				const char *t;
				int			tlen;

				if (feature(node, columns[i], &t, &tlen))
					values[NUM_POS + 1 + i] = make_text(t, tlen);
				else if (i == 0 || !has_field(node, columns[i]))
					/* 未知語 */
					values[NUM_POS + 1 + i] = make_text(node->surface, node->length);
				else
					nulls[NUM_POS + 1 + i] = true;
			}

			ctx = MemoryContextSwitchTo(funcctx->multi_call_memory_ctx);
			tuple = heap_form_tuple(tupdesc, values, nulls);
			tuples = lappend(tuples, tuple);
			MemoryContextSwitchTo(ctx);
		}

		funcctx->max_calls = list_length(tuples);
		funcctx->user_fctx = tuples;

		PG_FREE_IF_COPY(txt, 0);
	}
	else
	{
		funcctx = SRF_PERCALL_SETUP();
		tuples = funcctx->user_fctx;
	}

	if (tuples == NIL)
		SRF_RETURN_DONE(funcctx);

	tuple = linitial(tuples);
	funcctx->user_fctx = tuples = list_delete_first(tuples);
	result = heap_copytuple(tuple);
	pfree(tuple);

	SRF_RETURN_NEXT(funcctx, HeapTupleGetDatum(result));
}

/*
 * ja_normalize - 文字を正規化する.
 */
Datum
ja_normalize(PG_FUNCTION_ARGS)
{
	Datum			r;
	text		   *txt = PG_GETARG_TEXT_PP(0);
	StringInfoData	str;

	initStringInfo(&str);
	normalize(&str, VARDATA_ANY(txt), VARSIZE_ANY_EXHDR(txt), (append_t) appendBinaryStringInfo);
	PG_FREE_IF_COPY(txt, 0);

	r = CStringGetTextDatum(str.data);
	pfree(str.data);

	PG_RETURN_DATUM(r);
}

/*
 * ja_wakachi - スペース区切りで分かち書きする.
 */
Datum
ja_wakachi(PG_FUNCTION_ARGS)
{
	mecab_t		   *mecab = mecab_acquire();
	text		   *r;
	text		   *txt = PG_GETARG_TEXT_PP(0);
	const char	   *wakati;
	size_t			rlen;

	wakati = mecab_sparse_tostr2(mecab, VARDATA_ANY(txt), VARSIZE_ANY_EXHDR(txt));
	mecab_assert(wakati);
	PG_FREE_IF_COPY(txt, 0);

	/*
	 * 末尾に改行が付けられるので, 取り除く.
	 * FIXME: 元テキストが改行で終わっている場合には取り除くべきではない.
	 */
	rlen = strlen(wakati);
	while (rlen > 0 && (wakati[rlen-1] == ' ' || wakati[rlen-1] == '\n'))
		rlen--;

	r = (text *) palloc(rlen + VARHDRSZ);
	SET_VARSIZE(r, rlen + VARHDRSZ);

	memcpy(VARDATA(r), wakati, rlen);

	PG_RETURN_TEXT_P(r);
}

/*
 * furigana - フリガナを得る.
 */
Datum
furigana(PG_FUNCTION_ARGS)
{
	mecab_t		   *mecab = mecab_acquire();
	text		   *txt = PG_GETARG_TEXT_PP(0);
	StringInfoData	str;
	const mecab_node_t *node;

	node = mecab_sparse_tonode2(mecab,
			VARDATA_ANY(txt), VARSIZE_ANY_EXHDR(txt));
	mecab_assert(node);

	initStringInfo(&str);

	for (; node != NULL; node = node->next)
	{
		const char	   *ruby;
		int				rubylen;

		/* 文頭, 文末は無視. */
		switch (node->stat)
		{
		case MECAB_BOS_NODE:
		case MECAB_EOS_NODE:
			continue;
		}

		if (feature(node, dict_format->ruby, &ruby, &rubylen))
			appendBinaryStringInfo(&str, ruby, rubylen);
		else
			appendBinaryStringInfo(&str, node->surface, node->length);
	}

	PG_FREE_IF_COPY(txt, 0);

	PG_RETURN_DATUM(CStringGetTextDatum(str.data));
}

/*
 * カタカナ -> ひらがな
 */
Datum
hiragana(PG_FUNCTION_ARGS)
{
	text		   *txt = PG_GETARG_TEXT_PP(0);
	const char	   *src = VARDATA_ANY(txt);
	size_t			srclen = VARSIZE_ANY_EXHDR(txt);
	StringInfoData	str;

	initStringInfo(&str);

	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		hiragana_utf8(&str, src, srclen);
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		hiragana_eucjp(&str, src, srclen);
		break;
	default: /* not supported */
		appendBinaryStringInfo(&str, src, srclen);
		break;
	}

	PG_FREE_IF_COPY(txt, 0);

	PG_RETURN_DATUM(CStringGetTextDatum(str.data));
}

/*
 * ひらがな -> カタカナ
 */
Datum
katakana(PG_FUNCTION_ARGS)
{
	text		   *txt = PG_GETARG_TEXT_PP(0);
	const char	   *src = VARDATA_ANY(txt);
	size_t			srclen = VARSIZE_ANY_EXHDR(txt);
	StringInfoData	str;

	initStringInfo(&str);

	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		katakana_utf8(&str, src, srclen);
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		katakana_eucjp(&str, src, srclen);
		break;
	default: /* not supported */
		appendBinaryStringInfo(&str, src, srclen);
		break;
	}

	PG_FREE_IF_COPY(txt, 0);

	PG_RETURN_DATUM(CStringGetTextDatum(str.data));
}

/*
 * ja_dictionary_info - 使用中の辞書の情報を返す.
 */
Datum
ja_dictionary_info(PG_FUNCTION_ARGS)
{
	FuncCallContext	   *funcctx;
	const mecab_dictionary_info_t *dict;
	Datum				values[NUM_DICT_INFO];
	bool				nulls[NUM_DICT_INFO] = { 0 };

	if (SRF_IS_FIRSTCALL())
	{
		mecab_t		   *mecab = mecab_acquire();
		TupleDesc		tupdesc;
		MemoryContext	ctx;

		funcctx = SRF_FIRSTCALL_INIT();
		ctx = MemoryContextSwitchTo(funcctx->multi_call_memory_ctx);
		if (get_call_result_type(fcinfo, NULL, &tupdesc) != TYPEFUNC_COMPOSITE)
			elog(ERROR, "return and sql tuple descriptions are incompatible");
		funcctx->tuple_desc = BlessTupleDesc(tupdesc);
		MemoryContextSwitchTo(ctx);

		/* MeCab が保持している領域なので、コピーしなくてよい. */
		funcctx->user_fctx = (void *) mecab_dictionary_info(mecab);
	}

	funcctx = SRF_PERCALL_SETUP();
	dict = (const mecab_dictionary_info_t *) funcctx->user_fctx;
	if (dict == NULL)
		SRF_RETURN_DONE(funcctx);
	funcctx->user_fctx = (void *) dict->next;

	values[0] = CStringGetTextDatum(dict->type == MECAB_USR_DIC ? "user" : "system");
	values[1] = CStringGetTextDatum(dict_format->name);
	values[2] = CStringGetTextDatum(dict->filename);
	values[3] = CStringGetTextDatum(dict->charset);
	values[4] = Int64GetDatum((int64) dict->size);

	SRF_RETURN_NEXT(funcctx, HeapTupleGetDatum(
		heap_form_tuple(funcctx->tuple_desc, values, nulls)));
}

/*
 * next_field - CSV文字列の先頭の列を切り出し、次の列の位置を返す.
 *  UniDic にはカンマを含むため引用符で囲まれた列がある.
 */
static const char *
next_field(const char *csv, const char **t, int *tlen)
{
	const char *end;

	if (csv[0] == '"' && (end = strchr(csv + 1, '"')) != NULL)
	{
		*t = csv + 1;
		*tlen = end - *t;
		csv = end + 1;
		end = strchr(csv, ',');
	}
	else
	{
		end = strchr(csv, ',');
		*t = csv;
		*tlen = (end == NULL ? strlen(csv) : end - csv);
	}

	return end == NULL ? NULL : end + 1;
}

/*
 * has_field - CSV文字列にn番目の列があるか?
 */
static bool
has_field(const mecab_node_t *node, int n)
{
	const char *csv = node->feature;
	const char *t;
	int			tlen;

	for (; n > 0 && csv != NULL; n--)
		csv = next_field(csv, &t, &tlen);

	return csv != NULL;
}

/*
 * feature - CSV文字列のn番目の列を返す.
 */
static bool
feature(const mecab_node_t *node, int n, const char **t, int *tlen)
{
	const char *csv = node->feature;
	const char *field;
	int			len;

	for (; n > 0 && csv != NULL; n--)
		csv = next_field(csv, &field, &len);
	if (csv == NULL)
		return false;

	next_field(csv, &field, &len);
	if (len == 0 || (len == 1 && field[0] == '*'))
		return false;

	*t = field;
	*tlen = len;
	return true;
}

/*
 * normalize - 文字を正規化する.
 *  カタカナ : 半角 -> 全角
 *  英数文字 : 全角 -> 半角
 */
static void
normalize(StringInfo dst, const char *src, size_t srclen, append_t append)
{
	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		normalize_utf8(dst, src, srclen, append);
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		normalize_eucjp(dst, src, srclen, append);
		break;
	default: /* not supported */
		appendBinaryStringInfo(dst, src, srclen);
		break;
	}
}

/*
 * lexize - 単語を正規化する.
 */
static char *
lexize(const char *str, size_t len)
{
	char *r;

	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		r = lexize_utf8(str, len);
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		r = lexize_eucjp(str, len);
		break;
	default: /* not supported */
		r = palloc(len + 1);
		memcpy(r, str, len);
		r[len] = '\0';
		break;
	}

	return r;
}

/*
 * is_formal_noun - UniDic の普通名詞のうち、無視すべき形式名詞か?
 */
static bool
is_formal_noun(const mecab_node_t *node)
{
	const IgnorableWord *noun;

	if (strncmp(node->feature, COMMON_NOUN_UTF8.word, COMMON_NOUN_UTF8.len) != 0)
		return false;

	for (noun = FORMAL_NOUN_UTF8; noun->len > 0; noun++)
	{
		if (node->length == noun->len &&
			memcmp(node->surface, noun->word, noun->len) == 0)
			return true;
	}

	return false;
}

/*
 * ignore - 無視すべき単語か?
 */
static bool
ignore(const mecab_node_t *node)
{
	const IgnorableWord *ignore;

	switch (GetDatabaseEncoding())
	{
	case PG_UTF8:
		if (dict_format == &FORMAT_UNIDIC)
		{
			if (is_formal_noun(node))
				return true;
			ignore = IGNORE_UNIDIC_UTF8;
		}
		else
			ignore = IGNORE_UTF8;
		break;
	case PG_EUC_JP:
	case PG_EUC_JIS_2004:
		ignore = IGNORE_EUCJP;
		break;
	default: /* not supported */
		return false;
	}

	/* feature は CSV であり、最初の列が品詞を表す. */
	for (; ignore->len > 0; ignore++)
	{
		if (strncmp(node->feature, ignore->word, ignore->len) == 0)
			return true;
	}

	return false;
}

/*
 * 全角文字列と半角文字連結する場合は間にスペースを補う.
 */
static void
appendString(StringInfo dst, const unsigned char *src, int srclen)
{
	if (srclen == 1 && !isprint(src[0]))
	{
		if (dst->len == 0 || *StringInfoTail(dst, 1) != SEPARATOR_CHAR)
			appendStringInfoChar(dst, SEPARATOR_CHAR);
	}
	else if (dst->len > 1)
	{
		if (*StringInfoTail(dst, 1) == SEPARATOR_CHAR)
		{
			bool ishigh = IS_HIGHBIT_SET(*StringInfoTail(dst, 2));
			if (srclen == 1 && !ishigh)
			{
				/* "A[改行]A" ⇒ "A A" */
				*StringInfoTail(dst, 1) = ' ';
			}
			else if (ishigh)
			{
				/* "あ[改行]あ" ⇒ "ああ" */
				dst->len--;
			}
		}
		else
		{
			bool ishigh = IS_HIGHBIT_SET(*StringInfoTail(dst, 1));
			if ((srclen == 1 && ishigh) || (srclen > 1 && !ishigh))
				appendStringInfoChar(dst, SEPARATOR_CHAR);
		}
		appendBinaryStringInfo(dst, (const char *) src, srclen);
	}
	else
	{
		appendBinaryStringInfo(dst, (const char *) src, srclen);
	}
}
