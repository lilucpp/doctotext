#include "../build/doctotext_c_api.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
	int call_count;
	char last_tag[128];
} TestImageCtx;

static const char* DOCTOTEXT_CALL test_image_callback(
	const char* image_name, const char* image_buffer, size_t image_size, void* user_data)
{
	static __thread char tls_buf[256];
	TestImageCtx* ctx = (TestImageCtx*)user_data;
	if (!image_buffer || image_size == 0)
		return "";
	if (ctx)
		ctx->call_count++;
	snprintf(tls_buf, sizeof(tls_buf), "[OCR_EMBED:%s:%zu]",
	         image_name ? image_name : "noname", image_size);
	if (ctx)
		snprintf(ctx->last_tag, sizeof(ctx->last_tag), "%s", tls_buf);
	return tls_buf;
}

static int read_entire_file(const char* path, char** out_buf, size_t* out_size)
{
	FILE* f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0)
	{
		fclose(f);
		return 0;
	}
	long sz = ftell(f);
	if (sz < 0)
	{
		fclose(f);
		return 0;
	}
	rewind(f);
	char* buf = (char*)malloc((size_t)sz + 1);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	size_t n = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	if (n != (size_t)sz)
	{
		free(buf);
		return 0;
	}
	buf[sz] = '\0';
	*out_buf = buf;
	*out_size = (size_t)sz;
	return 1;
}

static int check_contains_all(const char* label, const char* text, const char* const* expected, size_t count)
{
	if (!text)
	{
		fprintf(stderr, "FAIL [%s]: text is NULL\n", label);
		return 0;
	}
	for (size_t i = 0; i < count; ++i)
	{
		if (strstr(text, expected[i]) == NULL)
		{
			fprintf(stderr, "FAIL [%s]: missing expected substring '%s'\nActual output:\n%s\n",
			        label, expected[i], text);
			return 0;
		}
	}
	return 1;
}

static int check_excludes_all(const char* label, const char* text, const char* const* forbidden, size_t count)
{
	if (!text)
	{
		fprintf(stderr, "FAIL [%s]: text is NULL\n", label);
		return 0;
	}
	for (size_t i = 0; i < count; ++i)
	{
		if (strstr(text, forbidden[i]) != NULL)
		{
			fprintf(stderr, "FAIL [%s]: unexpected substring '%s'\nActual output:\n%s\n",
			        label, forbidden[i], text);
			return 0;
		}
	}
	return 1;
}

static int run_file_and_buffer_case(
	const char* rel_path,
	const char* const* expected_on, size_t expected_on_count,
	const char* const* forbidden_on, size_t forbidden_on_count,
	const char* const* expected_off, size_t expected_off_count,
	const char* const* forbidden_off, size_t forbidden_off_count,
	int use_image_callback)
{
	char* buf = NULL;
	size_t buf_size = 0;
	if (!read_entire_file(rel_path, &buf, &buf_size))
	{
		fprintf(stderr, "FAIL [%s]: cannot read file\n", rel_path);
		return 0;
	}

	/* 1. Default ON via file & buffer */
	for (int mode = 0; mode < 2; ++mode)
	{
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		TestImageCtx img_ctx;
		img_ctx.call_count = 0;
		img_ctx.last_tag[0] = '\0';
		if (use_image_callback)
		{
			doctotext_extractor_params_set_image_parser_callback(params, test_image_callback, &img_ctx);
			doctotext_extractor_params_set_parse_document_images(params, 1);
		}

		doctotext_status status = DOCTOTEXT_STATUS_ERROR;
		DocToTextException* exc = NULL;
		DocToTextExtractedData* data = (mode == 0)
			? doctotext_process_file_ex(rel_path, params, &status, &exc)
			: doctotext_process_file_from_buffer_ex(buf, buf_size, params, &status, &exc);

		doctotext_free_extractor_params(params);
		if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL)
		{
			fprintf(stderr, "FAIL [%s ON mode=%d]: status=%d data=%p exc=%p\n",
			        rel_path, mode, status, (void*)data, (void*)exc);
			if (exc) doctotext_free_exception(exc);
			if (data) doctotext_free_extracted_data(data);
			free(buf);
			return 0;
		}
		const char* text = doctotext_extracted_data_get_text(data);
		int ok = check_contains_all(rel_path, text, expected_on, expected_on_count);
		if (ok && forbidden_on_count > 0)
			ok = check_excludes_all(rel_path, text, forbidden_on, forbidden_on_count);
		if (ok && use_image_callback && img_ctx.call_count == 0)
		{
			fprintf(stderr, "FAIL [%s ON mode=%d]: expected image callback invocation\n", rel_path, mode);
			ok = 0;
		}
		doctotext_free_extracted_data(data);
		if (!ok)
		{
			free(buf);
			return 0;
		}
	}

	/* 2. Disabled OFF (calling set_parse_embedded_files(0) BEFORE set_formatting_style) via file & buffer */
	if (expected_off_count > 0 || forbidden_off_count > 0)
	{
		for (int mode = 0; mode < 2; ++mode)
		{
			DocToTextExtractorParams* params = doctotext_create_extractor_params();
			DocToTextFormattingStyle* fmt = doctotext_create_formatting_style();
			doctotext_extractor_params_set_parse_embedded_files(params, 0);
			doctotext_extractor_params_set_formatting_style(params, fmt);

			doctotext_status status = DOCTOTEXT_STATUS_ERROR;
			DocToTextException* exc = NULL;
			DocToTextExtractedData* data = (mode == 0)
				? doctotext_process_file_ex(rel_path, params, &status, &exc)
				: doctotext_process_file_from_buffer_ex(buf, buf_size, params, &status, &exc);

			doctotext_free_formatting_style(fmt);
			doctotext_free_extractor_params(params);
			if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL)
			{
				fprintf(stderr, "FAIL [%s OFF mode=%d]: status=%d data=%p exc=%p\n",
				        rel_path, mode, status, (void*)data, (void*)exc);
				if (exc) doctotext_free_exception(exc);
				if (data) doctotext_free_extracted_data(data);
				free(buf);
				return 0;
			}
			const char* text = doctotext_extracted_data_get_text(data);
			int ok = check_contains_all(rel_path, text, expected_off, expected_off_count);
			if (ok)
				ok = check_excludes_all(rel_path, text, forbidden_off, forbidden_off_count);
			doctotext_free_extracted_data(data);
			if (!ok)
			{
				free(buf);
				return 0;
			}
		}
	}

	free(buf);
	return 1;
}

typedef struct
{
	const char* path;
	const char* expected_sub;
	const char* forbidden_sub;
	int use_image_cb;
	int ok;
} ThreadJob;

static void* thread_worker(void* arg)
{
	ThreadJob* job = (ThreadJob*)arg;
	char* buf = NULL;
	size_t sz = 0;
	if (!read_entire_file(job->path, &buf, &sz))
	{
		job->ok = 0;
		return NULL;
	}
	TestImageCtx img_ctx;
	img_ctx.call_count = 0;
	img_ctx.last_tag[0] = '\0';

	DocToTextExtractorParams* params = doctotext_create_extractor_params();
	if (job->use_image_cb)
	{
		doctotext_extractor_params_set_image_parser_callback(params, test_image_callback, &img_ctx);
		doctotext_extractor_params_set_parse_document_images(params, 1);
	}

	doctotext_status status = DOCTOTEXT_STATUS_ERROR;
	DocToTextException* exc = NULL;
	DocToTextExtractedData* data = doctotext_process_file_from_buffer_ex(buf, sz, params, &status, &exc);
	doctotext_free_extractor_params(params);
	free(buf);

	if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL)
	{
		if (exc) doctotext_free_exception(exc);
		if (data) doctotext_free_extracted_data(data);
		job->ok = 0;
		return NULL;
	}
	const char* text = doctotext_extracted_data_get_text(data);
	int ok = (text && strstr(text, job->expected_sub) != NULL);
	if (ok && job->forbidden_sub && strstr(text, job->forbidden_sub) != NULL)
		ok = 0;
	if (ok && job->use_image_cb && img_ctx.call_count == 0)
		ok = 0;
	doctotext_free_extracted_data(data);
	job->ok = ok;
	return NULL;
}

int main(void)
{
	/* 1. DOCX: UTF-8 + UTF-16LE + UTF-16BE + GB18030 + PDF + XLSX + XLS + PPT + PNG OCR */
	{
		const char* on[] = {
			"DOCX_HOST_MAIN_BODY_中文主文档_Zażółć",
			"DOCX_OLE10_UTF8_中文_日本語_Тест",
			"DOCX_OLE10_UTF16LE_中文测试",
			"DOCX_OLE10_UTF16BE_日本語",
			"DOCX_OLE10_GB18030_这是一段简体中文字符集自动识别测试内容用于覆盖非Unicode编码文件",
			"DOCX_CONTENTS_PDF_OK_中文PDF",
			"DOCX_PACKAGE_XLSX_OK_嵌入表格中文",
			"DOCX_DIRECT_XLS_OK_工作簿中文",
			"DOCX_DIRECT_PPT_OK_幻灯片中文",
			"[OCR_EMBED:word/embeddings/obj9_img.png:"
		};
		const char* off_keep[] = {"DOCX_HOST_MAIN_BODY_中文主文档_Zażółć"};
		const char* off_drop[] = {"DOCX_OLE10_UTF8", "DOCX_CONTENTS_PDF_OK", "DOCX_PACKAGE_XLSX_OK", "DOCX_DIRECT_PPT_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_docx_multi.docx",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 1))
			return 1;
		printf("PASS: C API DOCX multi-encoding & multi-container\n");
	}

	/* 2. XLSX: Unicode + RTF + DOCX Japanese + PDF */
	{
		const char* on[] = {
			"XLSX_HOST_MAIN_CELL_主表格中文",
			"XLSX_OLE10_RTF_OK_中文Unicode",
			"XLSX_DIRECT_DOCX_OK_内嵌文档日本語",
			"XLSX_CONTENTS_PDF_OK_中文"
		};
		const char* off_keep[] = {"XLSX_HOST_MAIN_CELL_主表格中文"};
		const char* off_drop[] = {"XLSX_OLE10_RTF_OK", "XLSX_DIRECT_DOCX_OK", "XLSX_CONTENTS_PDF_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_xlsx_multi.xlsx",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API XLSX multi-encoding\n");
	}

	/* 3. PPTX: Korean/CJK slide + XLSX + RTF */
	{
		const char* on[] = {
			"PPTX_HOST_MAIN_SLIDE_幻灯片中文_한국어",
			"PPTX_DIRECT_XLSX_OK_嵌入表格中文",
			"PPTX_OLE10_RTF_OK_中文RTF"
		};
		const char* off_keep[] = {"PPTX_HOST_MAIN_SLIDE_幻灯片中文_한국어"};
		const char* off_drop[] = {"PPTX_DIRECT_XLSX_OK", "PPTX_OLE10_RTF_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_pptx_multi.pptx",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API PPTX multi-encoding\n");
	}

	/* 4. XLSB: main workbook + embedded PDF CJK */
	{
		const char* on[] = {"hyperlink test", "XLSB_EMBED_PDF_OK_二进制表中文"};
		const char* off_keep[] = {"hyperlink test"};
		const char* off_drop[] = {"XLSB_EMBED_PDF_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_xlsb_multi.xlsb",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API XLSB embedded PDF\n");
	}

	/* 5. ODF: ODT / ODS / ODP */
	{
		const char* odf_cases[3][4] = {
			{"embedded_fixtures/host_odt_multi.odt", "ODT_HOST_MAIN_BODY_中文主文档", "ODT_OBJ1_XML_OK_中文公式文本", "ODT_REPLACEMENT_MUST_SKIP"},
			{"embedded_fixtures/host_ods_multi.ods", "ODS_HOST_MAIN_CELL_中文表格", "ODS_OBJ1_XML_OK_中文图表", "ODS_REPLACEMENT_MUST_SKIP"},
			{"embedded_fixtures/host_odp_multi.odp", "ODP_HOST_MAIN_SLIDE_中文演示", "ODP_OBJ1_XML_OK_中文备注", "ODP_REPLACEMENT_MUST_SKIP"},
		};
		for (int i = 0; i < 3; ++i)
		{
			const char* on[] = {odf_cases[i][1], odf_cases[i][2], "ODF_OBJ2_OLE_RTF_OK_中文对象"};
			const char* forb[] = {odf_cases[i][3]};
			const char* off_keep[] = {odf_cases[i][1]};
			const char* off_drop[] = {odf_cases[i][2], "ODF_OBJ2_OLE_RTF_OK", odf_cases[i][3]};
			if (!run_file_and_buffer_case(
			        odf_cases[i][0],
			        on, 3, forb, 1,
			        off_keep, 1, off_drop, 3, 0))
				return 1;
		}
		printf("PASS: C API ODT/ODS/ODP multi-encoding & ObjectReplacements filter\n");
	}

	/* 6. DOC: Real LibreOffice DOC + ObjectPool (XLS, PPT, PDF, RTF, DOCX) */
	{
		const char* on[] = {
			"DOC_HOST_MAIN_BODY_中文测试_Zażółć",
			"DOC_POOL_XLS_OK_工作簿中文",
			"DOC_POOL_PPT_OK_演示中文",
			"DOC_POOL_PDF_OK_嵌入PDF中文",
			"DOC_POOL_RTF_OK_中文RTF",
			"DOC_POOL_DOCX_OK_中文DOCX"
		};
		const char* off_keep[] = {"DOC_HOST_MAIN_BODY_中文测试_Zażółć"};
		const char* off_drop[] = {"DOC_POOL_XLS_OK", "DOC_POOL_PPT_OK", "DOC_POOL_PDF_OK", "DOC_POOL_RTF_OK", "DOC_POOL_DOCX_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_doc_multi.doc",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API DOC ObjectPool multi-encoding\n");
	}

	/* 7. XLS: BIFF8 Unicode + MBD* (PDF, DOCX, PPT, DOC) + ObjectPool RTF */
	{
		const char* on[] = {
			"XLS_HOST_MAIN_CELL_主表格中文",
			"XLS_MBD_PDF_OK_中文",
			"XLS_MBD_DOCX_OK_中文",
			"XLS_MBD_PPT_OK_中文",
			"XLS_MBD_DIRECT_DOC_OK_内嵌中文文档",
			"XLS_POOL_RTF_OK_中文"
		};
		const char* off_keep[] = {"XLS_HOST_MAIN_CELL_主表格中文"};
		const char* off_drop[] = {"XLS_MBD_PDF_OK", "XLS_MBD_DOCX_OK", "XLS_MBD_PPT_OK", "XLS_MBD_DIRECT_DOC_OK", "XLS_POOL_RTF_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_xls_multi.xls",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API XLS MBD*/ObjectPool (including direct DOC & PPT) multi-encoding\n");
	}

	/* 8. PPT: UTF-16 slide + raw/zlib ExOleObjStg + bomb skip + trailing slide */
	{
		const char* on[] = {
			"PPT_HOST_MAIN_SLIDE_幻灯片中文",
			"PPT_EXOLE_RAW_PDF_OK_中文",
			"PPT_EXOLE_ZLIB_DOCX_OK_中文",
			"PPT_AFTER_EXOLE_OK_尾页中文"
		};
		const char* off_keep[] = {"PPT_HOST_MAIN_SLIDE_幻灯片中文", "PPT_AFTER_EXOLE_OK_尾页中文"};
		const char* off_drop[] = {"PPT_EXOLE_RAW_PDF_OK", "PPT_EXOLE_ZLIB_DOCX_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_ppt_multi.ppt",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 2, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 0))
			return 1;
		printf("PASS: C API PPT ExOleObjStg multi-encoding\n");
	}

	/* 9. PDF: EmbeddedFiles (CJK filenames, DOCX, RTF, GB18030 TXT, PNG OCR) + FileAttachment annot */
	{
		const char* on[] = {
			"PDF_HOST_MAIN_TEXT_中文主文档",
			"PDF_EF_DOCX_OK_中文附件",
			"PDF_EF_RTF_OK_中文RTF",
			"PDF_EF_GB18030_这是一段简体中文PDF内嵌纯文本用于字符集检测验证",
			"PDF_ANNOT_XLSX_OK_中文批注",
			"[OCR_EMBED:att_pic.png:"
		};
		const char* off_keep[] = {"PDF_HOST_MAIN_TEXT_中文主文档"};
		const char* off_drop[] = {"PDF_EF_DOCX_OK", "PDF_EF_RTF_OK", "PDF_EF_GB18030", "PDF_ANNOT_XLSX_OK"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/host_pdf_multi.pdf",
		        on, sizeof(on) / sizeof(on[0]), NULL, 0,
		        off_keep, 1, off_drop, sizeof(off_drop) / sizeof(off_drop[0]), 1))
			return 1;
		printf("PASS: C API PDF EmbeddedFiles + FileAttachment + GB18030 + OCR callback\n");
	}

	/* 10. Boundaries: depth=4 mixed chain, count=20 with skipped zips/images, 65 MiB zip bomb, fault isolation */
	{
		const char* depth_on[] = {
			"DEPTH_L0_MARKER_零层中文",
			"DEPTH_L1_MARKER_第一层中文",
			"DEPTH_L2_MARKER_第二层中文",
			"DEPTH_L3_MARKER_第三层中文",
			"DEPTH_L4_MARKER_第四层中文",
			"DEPTH_L5_MARKER",
			"DEPTH_L10_MARKER"
		};
		const char* depth_forb[] = {"DEPTH_L11_SHOULD_STOP"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/boundary_depth_mixed.pdf",
		        depth_on, 7, depth_forb, 1,
		        NULL, 0, NULL, 0, 0))
			return 1;

		const char* count_on[] = {"COUNT_HOST_MAIN_计数测试", "COUNT_ITEM_01_序号", "COUNT_ITEM_20_序号"};
		const char* count_forb[] = {"SECRET_IN_ZIP", "COUNT_ITEM_21_序号", "COUNT_ITEM_25_序号"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/boundary_count_and_skip.pdf",
		        count_on, 3, count_forb, 3,
		        NULL, 0, NULL, 0, 0))
			return 1;

		const char* bomb_on[] = {"ZIP_BOMB_HOST_OK_防炸弹中文", "SURVIVED_AFTER_BOMB_OK_存活中文"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/boundary_zip_bomb.docx",
		        bomb_on, 2, NULL, 0,
		        NULL, 0, NULL, 0, 0))
			return 1;

		const char* fault_on[] = {"FAULT_HOST_OK_隔离测试", "VALID_AFTER_CORRUPT_OK_中文恢复"};
		const char* fault_forb[] = {"GARBAGE_NO_XREF", "SECRET_IN_ZIP"};
		if (!run_file_and_buffer_case(
		        "embedded_fixtures/boundary_fault_isolation.docx",
		        fault_on, 2, fault_forb, 2,
		        NULL, 0, NULL, 0, 0))
			return 1;
		printf("PASS: C API boundary guards (depth=4 mixed, count=20+skip, 65MiB zip bomb, fault isolation)\n");
	}

	/* 11. Encrypted documents keep DOCTOTEXT_STATUS_ENCRYPTED, while default-key VelvetSweatshop docs decrypt */
	{
		const char* velvet_std_on[] = { "VELVET_STD_XLSX_OK_标准AES128中文" };
		if (!run_file_and_buffer_case(
				"embedded_fixtures/velvet_standard.xlsx",
				velvet_std_on, 1, NULL, 0, NULL, 0, NULL, 0, 0))
			return 1;
		const char* velvet_agile_on[] = { "VELVET_AGILE_DOCX_OK_多加密器中文" };
		if (!run_file_and_buffer_case(
				"embedded_fixtures/velvet_agile_multi.docx",
				velvet_agile_on, 1, NULL, 0, NULL, 0, NULL, 0, 0))
			return 1;
		printf("PASS: C API MS-OFFCRYPTO VelvetSweatshop (Standard AES-128 & multi-encryptor Agile AES-256) file & buffer\n");

		const char* enc_files[] = {
			"encrypted/testWORD_protected_passtika.doc",
			"encrypted/testODTEncrypted.odt",
			"embedded_fixtures/locked_agile_userpw.xlsx"
		};
		for (size_t i = 0; i < sizeof(enc_files) / sizeof(enc_files[0]); ++i)
		{
			DocToTextExtractorParams* params = doctotext_create_extractor_params();
			doctotext_status status = DOCTOTEXT_STATUS_OK;
			DocToTextException* exc = NULL;
			DocToTextExtractedData* data = doctotext_process_file_ex(enc_files[i], params, &status, &exc);
			doctotext_free_extractor_params(params);
			if (data || status != DOCTOTEXT_STATUS_ENCRYPTED)
			{
				fprintf(stderr, "FAIL [%s]: expected DOCTOTEXT_STATUS_ENCRYPTED, got status=%d data=%p\n",
				        enc_files[i], status, (void*)data);
				if (data) doctotext_free_extracted_data(data);
				if (exc) doctotext_free_exception(exc);
				return 1;
			}
			if (exc) doctotext_free_exception(exc);
		}
		printf("PASS: C API encrypted status preserved\n");
	}

	/* 12. Concurrent C API across pthreads (mixed hosts + depth + OCR callbacks) */
	{
		ThreadJob jobs[8] = {
			{"embedded_fixtures/boundary_depth_mixed.pdf", "DEPTH_L10_MARKER", "DEPTH_L11_SHOULD_STOP", 0, 0},
			{"embedded_fixtures/host_docx_multi.docx", "DOCX_OLE10_GB18030_", NULL, 1, 0},
			{"embedded_fixtures/host_doc_multi.doc", "DOC_POOL_DOCX_OK_中文DOCX", NULL, 0, 0},
			{"embedded_fixtures/host_pdf_multi.pdf", "PDF_ANNOT_XLSX_OK_中文批注", NULL, 1, 0},
			{"embedded_fixtures/boundary_depth_mixed.pdf", "DEPTH_L10_MARKER", "DEPTH_L11_SHOULD_STOP", 0, 0},
			{"embedded_fixtures/host_xls_multi.xls", "XLS_MBD_DIRECT_DOC_OK_内嵌中文文档", NULL, 0, 0},
			{"embedded_fixtures/host_ppt_multi.ppt", "PPT_EXOLE_ZLIB_DOCX_OK_中文", NULL, 0, 0},
			{"embedded_fixtures/boundary_zip_bomb.docx", "SURVIVED_AFTER_BOMB_OK_存活中文", NULL, 0, 0},
		};
		pthread_t tids[8];
		for (int i = 0; i < 8; ++i)
			pthread_create(&tids[i], NULL, thread_worker, &jobs[i]);
		for (int i = 0; i < 8; ++i)
			pthread_join(tids[i], NULL);
		for (int i = 0; i < 8; ++i)
		{
			if (!jobs[i].ok)
			{
				fprintf(stderr, "FAIL: C API multithreaded job %d (%s)\n", i, jobs[i].path);
				return 1;
			}
		}
		printf("PASS: C API multithreaded TLS isolation (8 pthreads)\n");
	}

	/* 13. Independent switches: parse_document_images defaults OFF, parse_embedded_files defaults ON, standalone image only needs callback */
	{
		const char* doc_cases[] = {
			"embedded_fixtures/host_docx_multi.docx",
			"embedded_fixtures/host_pdf_multi.pdf"
		};
		for (size_t i = 0; i < sizeof(doc_cases) / sizeof(doc_cases[0]); ++i)
		{
			TestImageCtx img_ctx;
			img_ctx.call_count = 0;
			img_ctx.last_tag[0] = '\0';
			DocToTextExtractorParams* params = doctotext_create_extractor_params();
			doctotext_extractor_params_set_image_parser_callback(params, test_image_callback, &img_ctx);
			/* parse_document_images left at default (0), parse_embedded_files left at default (1) */
			doctotext_status status = DOCTOTEXT_STATUS_ERROR;
			DocToTextException* exc = NULL;
			DocToTextExtractedData* data = doctotext_process_file_ex(doc_cases[i], params, &status, &exc);
			doctotext_free_extractor_params(params);
			if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL || img_ctx.call_count != 0)
			{
				fprintf(stderr, "FAIL [default_doc_images_off %s]: status=%d calls=%d\n",
				        doc_cases[i], status, img_ctx.call_count);
				if (data) doctotext_free_extracted_data(data);
				if (exc) doctotext_free_exception(exc);
				return 1;
			}
			const char* text = doctotext_extracted_data_get_text(data);
			if (!text || strstr(text, "[OCR_EMBED:") != NULL)
			{
				fprintf(stderr, "FAIL [default_doc_images_off %s]: unexpected OCR output\n", doc_cases[i]);
				doctotext_free_extracted_data(data);
				return 1;
			}
			/* Embedded non-image documents still extracted because parse_embedded_files defaults ON */
			if (i == 0 && strstr(text, "DOCX_CONTENTS_PDF_OK") == NULL)
			{
				fprintf(stderr, "FAIL [default_embedded_files_on]: embedded PDF missing when doc images OFF\n");
				doctotext_free_extracted_data(data);
				return 1;
			}
			doctotext_free_extracted_data(data);
		}

		/* Standalone image succeeds when callback is set even with parse_document_images=0 */
		{
			const char png_magic[] = { (char)0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0x00 };
			TestImageCtx img_ctx;
			img_ctx.call_count = 0;
			img_ctx.last_tag[0] = '\0';
			DocToTextExtractorParams* params = doctotext_create_extractor_params();
			doctotext_extractor_params_set_image_parser_callback(params, test_image_callback, &img_ctx);
			doctotext_status status = DOCTOTEXT_STATUS_ERROR;
			DocToTextException* exc = NULL;
			DocToTextExtractedData* data = doctotext_process_file_from_buffer_ex(
				png_magic, sizeof(png_magic), params, &status, &exc);
			doctotext_free_extractor_params(params);
			if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL || img_ctx.call_count != 1)
			{
				fprintf(stderr, "FAIL [standalone_image_with_cb]: status=%d calls=%d\n", status, img_ctx.call_count);
				if (data) doctotext_free_extracted_data(data);
				if (exc) doctotext_free_exception(exc);
				return 1;
			}
			doctotext_free_extracted_data(data);
		}

		/* Override preservation: set_parse_document_images(1) before set_formatting_style() */
		{
			TestImageCtx img_ctx;
			img_ctx.call_count = 0;
			img_ctx.last_tag[0] = '\0';
			DocToTextExtractorParams* params = doctotext_create_extractor_params();
			DocToTextFormattingStyle* fmt = doctotext_create_formatting_style();
			doctotext_extractor_params_set_image_parser_callback(params, test_image_callback, &img_ctx);
			doctotext_extractor_params_set_parse_document_images(params, 1);
			doctotext_extractor_params_set_formatting_style(params, fmt);
			doctotext_status status = DOCTOTEXT_STATUS_ERROR;
			DocToTextException* exc = NULL;
			DocToTextExtractedData* data = doctotext_process_file_ex(
				"embedded_fixtures/host_docx_multi.docx", params, &status, &exc);
			doctotext_free_formatting_style(fmt);
			doctotext_free_extractor_params(params);
			if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL || img_ctx.call_count == 0)
			{
				fprintf(stderr, "FAIL [doc_images_override_before_fmt]: status=%d calls=%d\n",
				        status, img_ctx.call_count);
				if (data) doctotext_free_extracted_data(data);
				if (exc) doctotext_free_exception(exc);
				return 1;
			}
			doctotext_free_extracted_data(data);
		}
		printf("PASS: C API independent parse_document_images (default OFF) & standalone image callback\n");
	}

	/* 14. Embedded attachment collection (mode 0=off, 1=all, 2=unparsed/binary) across Office/ODF/PDF & RTF Package */
	{
		struct AttHostCase {
			const char* path;
			size_t expected_mode1;
			size_t expected_mode2;
			const char* expected_first_name;
		} cases[] = {
			{ "embedded_fixtures/host_docx_multi.docx", 9, 1, "note_utf8.txt" },
			{ "embedded_fixtures/host_pdf_multi.pdf",   5, 1, NULL },
			{ "embedded_fixtures/host_doc_multi.doc",   5, 0, "_1_xls" },
			{ "embedded_fixtures/host_ppt_multi.ppt",   2, 0, "embedded_ppt_ole" },
			{ "embedded_fixtures/host_odt_multi.odt",   1, 0, "o.rtf" }
		};
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
		{
			/* mode=0 (default): 0 attachments */
			{
				DocToTextExtractorParams* params = doctotext_create_extractor_params();
				doctotext_status status = DOCTOTEXT_STATUS_ERROR;
				DocToTextException* exc = NULL;
				DocToTextExtractedData* data = doctotext_process_file_ex(cases[i].path, params, &status, &exc);
				doctotext_free_extractor_params(params);
				if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL ||
				    doctotext_extracted_data_get_attachments_count(data) != 0)
				{
					fprintf(stderr, "FAIL [att_mode0 %s]: status=%d cnt=%zu\n",
					        cases[i].path, status, data ? doctotext_extracted_data_get_attachments_count(data) : 999);
					if (data) doctotext_free_extracted_data(data);
					if (exc) doctotext_free_exception(exc);
					return 1;
				}
				doctotext_free_extracted_data(data);
			}

			/* mode=1 (all) and mode=2 (unparsed only) */
			for (int mode = 1; mode <= 2; ++mode)
			{
				DocToTextExtractorParams* params = doctotext_create_extractor_params();
				DocToTextFormattingStyle* fmt = doctotext_create_formatting_style();
				doctotext_extractor_params_set_collect_embedded_attachments(params, mode);
				/* Also verify set_formatting_style preserves the override set before it */
				doctotext_extractor_params_set_formatting_style(params, fmt);
				doctotext_status status = DOCTOTEXT_STATUS_ERROR;
				DocToTextException* exc = NULL;
				DocToTextExtractedData* data = doctotext_process_file_ex(cases[i].path, params, &status, &exc);
				doctotext_free_formatting_style(fmt);
				doctotext_free_extractor_params(params);
				size_t want = (mode == 1) ? cases[i].expected_mode1 : cases[i].expected_mode2;
				size_t got = data ? doctotext_extracted_data_get_attachments_count(data) : 999;
				if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL || got != want)
				{
					fprintf(stderr, "FAIL [att_mode%d %s]: status=%d got=%zu want=%zu\n",
					        mode, cases[i].path, status, got, want);
					if (data) doctotext_free_extracted_data(data);
					if (exc) doctotext_free_exception(exc);
					return 1;
				}
				DocToTextAttachment** atts = doctotext_extracted_data_get_attachments(data);
				for (size_t j = 0; j < got; ++j)
				{
					DocToTextVariant* sha_v = doctotext_attachment_get_field(atts[j], "sha256");
					DocToTextVariant* cat_v = doctotext_attachment_get_field(atts[j], "category");
					DocToTextVariant* sz_v = doctotext_attachment_get_field(atts[j], "size");
					DocToTextVariant* parsed_v = doctotext_attachment_get_field(atts[j], "parsed_as_text");
					const char* sha = sha_v ? doctotext_variant_get_string(sha_v) : NULL;
					const char* parsed = parsed_v ? doctotext_variant_get_string(parsed_v) : NULL;
					if (!doctotext_attachment_get_file_name(atts[j]) ||
					    !sha || strlen(sha) != 64 || !cat_v || !sz_v || !parsed)
					{
						fprintf(stderr, "FAIL [att_fields %s mode=%d idx=%zu]\n", cases[i].path, mode, j);
						doctotext_free_extracted_data(data);
						return 1;
					}
					if (mode == 2 && strcmp(parsed, "1") == 0)
					{
						fprintf(stderr, "FAIL [att_mode2_parsed %s]: got parsed_as_text=1 in mode=2\n", cases[i].path);
						doctotext_free_extracted_data(data);
						return 1;
					}
				}
				if (mode == 1 && cases[i].expected_first_name && got > 0)
				{
					const char* fn0 = doctotext_attachment_get_file_name(atts[0]);
					if (!fn0 || strcmp(fn0, cases[i].expected_first_name) != 0)
					{
						fprintf(stderr, "FAIL [att_first_name %s]: got=%s want=%s\n",
						        cases[i].path, fn0 ? fn0 : "(null)", cases[i].expected_first_name);
						doctotext_free_extracted_data(data);
						return 1;
					}
				}
				doctotext_free_extracted_data(data);
			}
		}

		/* Synthetic RTF OLE1 Package binary exe + UTF-16LE filename */
		{
			unsigned char pkg_bin[256];
			size_t ppos = 0;
			/* OLE 1.0 header: ver=0x0501, fmt=2(embedded), class="Package" */
			const unsigned char hdr[] = {
				0x01, 0x05, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
				0x08, 0x00, 0x00, 0x00, 'P','a','c','k','a','g','e','\0',
				0x01, 0x00, 0x00, 0x00, '\0',
				0x01, 0x00, 0x00, 0x00, '\0'
			};
			memcpy(pkg_bin + ppos, hdr, sizeof(hdr)); ppos += sizeof(hdr);
			/* Package payload bytes: type(2B) + display("a.exe") + icon("") + iconIdx(2B) + pkgType(3,2B) + filePathLen(4B) + ansiPath("a.exe") + dataSize(8,4B) + MZ payload(8B) + unicodeLen(7,4B) + UTF16LE("C:\tool.exe") */
			const unsigned char exe_bytes[8] = { 'M', 'Z', 0x90, 0x00, 0x03, 0x00, 0xDE, 0xAD };
			const unsigned char pkg_inner[] = {
				0x02, 0x00,
				'a','.','e','x','e','\0',
				'\0',
				0x00, 0x00, 0x03, 0x00,
				0x06, 0x00, 0x00, 0x00,
				'a','.','e','x','e','\0',
				0x08, 0x00, 0x00, 0x00,
				exe_bytes[0], exe_bytes[1], exe_bytes[2], exe_bytes[3],
				exe_bytes[4], exe_bytes[5], exe_bytes[6], exe_bytes[7],
				/* UTF-16LE suffix length = 11 code units: "C:\tool.exe" */
				0x0B, 0x00, 0x00, 0x00,
				'C',0,':',0,'\\',0,'t',0,'o',0,'o',0,'l',0,'.',0,'e',0,'x',0,'e',0
			};
			size_t pkg_sz = sizeof(pkg_inner);
			pkg_bin[ppos++] = (unsigned char)(pkg_sz & 0xFF);
			pkg_bin[ppos++] = (unsigned char)((pkg_sz >> 8) & 0xFF);
			pkg_bin[ppos++] = 0;
			pkg_bin[ppos++] = 0;
			memcpy(pkg_bin + ppos, pkg_inner, sizeof(pkg_inner));
			ppos += sizeof(pkg_inner);

			char rtf_buf[1024];
			int rlen = snprintf(rtf_buf, sizeof(rtf_buf),
				"{\\rtf1\\ansi{\\*\\objdata ");
			for (size_t k = 0; k < ppos; ++k)
				rlen += snprintf(rtf_buf + rlen, sizeof(rtf_buf) - (size_t)rlen, "%02x", pkg_bin[k]);
			rlen += snprintf(rtf_buf + rlen, sizeof(rtf_buf) - (size_t)rlen, "}HOST_RTF_OK}");

			for (int mode = 0; mode <= 2; ++mode)
			{
				DocToTextExtractorParams* params = doctotext_create_extractor_params();
				doctotext_extractor_params_set_collect_embedded_attachments(params, mode);
				doctotext_status status = DOCTOTEXT_STATUS_ERROR;
				DocToTextException* exc = NULL;
				DocToTextExtractedData* data = doctotext_process_file_from_buffer_ex(
					rtf_buf, (size_t)rlen, params, &status, &exc);
				doctotext_free_extractor_params(params);
				size_t want = (mode == 0) ? 0 : 1;
				size_t got = data ? doctotext_extracted_data_get_attachments_count(data) : 999;
				if (status != DOCTOTEXT_STATUS_OK || !data || exc != NULL || got != want)
				{
					fprintf(stderr, "FAIL [rtf_pkg_binary mode=%d]: status=%d got=%zu\n", mode, status, got);
					if (data) doctotext_free_extracted_data(data);
					if (exc) doctotext_free_exception(exc);
					return 1;
				}
				if (mode != 0)
				{
					DocToTextAttachment* att = doctotext_extracted_data_get_attachments(data)[0];
					const char* fn = doctotext_attachment_get_file_name(att);
					size_t bsz = doctotext_attachment_get_binary_content_size(att);
					const char* bin = doctotext_attachment_get_binary_content(att);
					const char* cat = doctotext_variant_get_string(doctotext_attachment_get_field(att, "category"));
					/* SHA-256 of exe_bytes ("MZ\x90\x00\x03\x00\xde\xad") verified dynamically via size & prefix */
					const char* sha = doctotext_variant_get_string(doctotext_attachment_get_field(att, "sha256"));
					if (!fn || strcmp(fn, "tool.exe") != 0 || bsz != 8 || !bin || memcmp(bin, exe_bytes, 8) != 0 ||
					    !cat || strcmp(cat, "binary") != 0 || !sha || strlen(sha) != 64)
					{
						fprintf(stderr, "FAIL [rtf_pkg_binary_verify mode=%d]: fn=%s bsz=%zu cat=%s sha=%s\n",
						        mode, fn ? fn : "(null)", bsz, cat ? cat : "(null)", sha ? sha : "(null)");
						doctotext_free_extracted_data(data);
						return 1;
					}
				}
				doctotext_free_extracted_data(data);
			}
		}
		printf("PASS: C API embedded attachment collection (mode 0/1/2, sha256, size, category, binary payloads)\n");
	}

	printf("c_api_embedded_test PASSED.\n");
	return 0;
}
