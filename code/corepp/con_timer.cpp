#include "con_timer.h"

#if defined(ARCHIVE_SUPPORTED)
#    include "../fgame/archive.h"
#endif

con_timer::con_timer(void)
{
    m_inttime    = 0;
    m_bDirty     = false;
    m_bHeapDirty = false;
    m_nextSeq    = 0;
}

void con_timer::EnsureHeap(void)
{
    if (!m_bHeapDirty) {
        return;
    }
    m_bHeapDirty = false;
    int count    = m_Elements.NumObjects();
    m_nextSeq    = 0;
    if (count > 0) {
        Element *a = m_Elements.AddressOfObjectAt(1);
        for (int i = 0; i < count; i++) {
            a[i].seq = m_nextSeq++;
        }
        for (int i = (count >> 1) - 1; i >= 0; i--) {
            SiftDown(i, count);
        }
    }
}

void con_timer::SiftUp(int idx)
{
    Element *a   = m_Elements.AddressOfObjectAt(1);
    Element  val = a[idx];

    while (idx > 0) {
        int parent = (idx - 1) >> 1;
        if (!Earlier(val, a[parent])) {
            break;
        }
        a[idx] = a[parent];
        idx    = parent;
    }

    a[idx] = val;
}

void con_timer::SiftDown(int idx, int count)
{
    Element *a    = m_Elements.AddressOfObjectAt(1);
    Element  val  = a[idx];
    int      half = count >> 1;

    while (idx < half) {
        int left  = (idx << 1) + 1;
        int right = left + 1;
        int best  = (right < count && Earlier(a[right], a[left])) ? right : left;

        if (!Earlier(a[best], val)) {
            break;
        }

        a[idx] = a[best];
        idx    = best;
    }

    a[idx] = val;
}

void con_timer::AddElement(Class *e, int inttime)
{
    Element element;

    EnsureHeap();
    element.obj     = e;
    element.inttime = inttime;
    element.seq     = m_nextSeq++;

    int count = m_Elements.AddObject(element);
    if (count > 1) {
        SiftUp(count - 1);
    }

    if (inttime <= m_inttime) {
        SetDirty();
    }
}

void con_timer::RemoveElement(Class *e)
{
    EnsureHeap();
    int count = m_Elements.NumObjects();
    if (count <= 0) {
        return;
    }

    Element *a       = m_Elements.AddressOfObjectAt(1);
    int      found   = -1;
    uint64_t bestSeq = 0;

    for (int i = 0; i < count; i++) {
        if (a[i].obj == e && (found < 0 || a[i].seq > bestSeq)) {
            found   = i;
            bestSeq = a[i].seq;
        }
    }

    if (found < 0) {
        return;
    }

    int last = count - 1;
    if (found == last) {
        m_Elements.RemoveObjectAt(count);
        return;
    }

    a[found] = a[last];
    m_Elements.RemoveObjectAt(count);

    int newCount = count - 1;
    if (found > 0 && Earlier(a[found], a[(found - 1) >> 1])) {
        SiftUp(found);
    } else {
        SiftDown(found, newCount);
    }
}

Class *con_timer::GetNextElement(int& foundtime)
{
    EnsureHeap();
    int count = m_Elements.NumObjects();
    if (count <= 0) {
        m_bDirty = false;
        return NULL;
    }

    Element *a = m_Elements.AddressOfObjectAt(1);
    if (a[0].inttime > m_inttime) {
        m_bDirty = false;
        return NULL;
    }

    Class *result = a[0].obj;
    foundtime     = a[0].inttime;

    if (count > 1) {
        a[0] = a[count - 1];
        m_Elements.RemoveObjectAt(count);
        SiftDown(0, count - 1);
    } else {
        m_Elements.RemoveObjectAt(1);
    }

    return result;
}

#if defined(ARCHIVE_SUPPORTED)

void con_timer::ArchiveElement(Archiver& arc, Element *e)
{
    arc.ArchiveObjectPointer(&e->obj);
    arc.ArchiveInteger(&e->inttime);
}

void con_timer::Archive(Archiver& arc)
{
    arc.ArchiveBool(&m_bDirty);
    arc.ArchiveInteger(&m_inttime);

    if (arc.Saving()) {
        // Write elements in original insertion (seq) order so equal-time firing
        // order is preserved across save/load and matches stock archives exactly.
        int count = m_Elements.NumObjects();
        if (count > 1 && !m_bHeapDirty) {
            Container<Element> ordered;
            ordered.Resize(count);
            const Element *src = m_Elements.AddressOfObjectAt(1);
            for (int i = 0; i < count; i++) {
                ordered.AddObject(src[i]);
            }
            Element *dst = ordered.AddressOfObjectAt(1);
            // Insertion sort by seq (typically small; strictly O(N log N) fallback not needed for <1000 timers,
            // use simple Shell/heapsort by seq for worst-case O(N log N)).
            for (int start = (count >> 1) - 1; start >= 0; start--) {
                int     root = start;
                Element v    = dst[root];
                while ((root << 1) + 1 < count) {
                    int child = (root << 1) + 1;
                    if (child + 1 < count && dst[child].seq < dst[child + 1].seq) {
                        child++;
                    }
                    if (!(v.seq < dst[child].seq)) {
                        break;
                    }
                    dst[root] = dst[child];
                    root      = child;
                }
                dst[root] = v;
            }
            for (int end = count - 1; end > 0; end--) {
                Element tmp = dst[end];
                dst[end]    = dst[0];
                int root    = 0;
                while ((root << 1) + 1 < end) {
                    int child = (root << 1) + 1;
                    if (child + 1 < end && dst[child].seq < dst[child + 1].seq) {
                        child++;
                    }
                    if (!(tmp.seq < dst[child].seq)) {
                        break;
                    }
                    dst[root] = dst[child];
                    root      = child;
                }
                dst[root] = tmp;
            }
            ordered.Archive(arc, con_timer::ArchiveElement);
        } else {
            m_Elements.Archive(arc, con_timer::ArchiveElement);
        }
    } else {
        m_Elements.Archive(arc, con_timer::ArchiveElement);
        // Defer heapify until after Archiver completes deferred ArchiveObjectPointer fixups!
        m_bHeapDirty = true;
    }
}
#endif
