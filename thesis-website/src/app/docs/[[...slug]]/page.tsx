import type { Metadata } from "next";
import { notFound } from "next/navigation";
import { DocsBody, DocsDescription, DocsPage, DocsTitle } from "fumadocs-ui/layouts/docs/page";
import defaultMdxComponents from "fumadocs-ui/mdx";
import { docsSource } from "@/lib/docs-source";

export const generateStaticParams = () => docsSource.generateParams();

export async function generateMetadata({ params }: PageProps<"/docs/[[...slug]]">): Promise<Metadata> {
  const page = docsSource.getPage((await params).slug);
  if (!page) notFound();
  return { title: `${page.data.title} | Thesis 文档`, description: page.data.description };
}

export default async function Page({ params }: PageProps<"/docs/[[...slug]]">) {
  const page = docsSource.getPage((await params).slug);
  if (!page) notFound();

  const { body: Content, toc } = page.data;
  return (
    <DocsPage
      toc={toc}
      tableOfContent={{ enabled: toc.length > 0 }}
      tableOfContentPopover={{ enabled: toc.length > 0 }}
    >
      <DocsTitle>{page.data.title}</DocsTitle>
      <DocsDescription>{page.data.description}</DocsDescription>
      <DocsBody><Content components={defaultMdxComponents} /></DocsBody>
    </DocsPage>
  );
}
